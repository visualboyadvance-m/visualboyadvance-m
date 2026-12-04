/*
 *  This file is part of wxSparkle, a wxWidgets port of WinSparkle
 *  (https://winsparkle.org)
 *
 *  Copyright (C) 2009-2026 Vaclav Slavik
 *  SPDX-License-Identifier: MIT (see COPYING)
 */

// The wxWebRequest backend (see http.h).
//
// wxWebRequest's asynchronous API is driven by events on the main thread,
// while DownloadFile() runs on a worker thread: the request is created and
// started on the main thread (CallAfter()), and its data is handed to the
// worker through a TransferRelay. (The synchronous API, which a worker could
// use directly, has no way to report progress or to be cancelled.)

#include "http.h"
#include "download_relay.h"

#include <wx/app.h>
#include <wx/event.h>
#include <wx/thread.h>
#include <wx/version.h>
#include <wx/versioninfo.h>
#include <wx/webrequest.h>

#include <memory>
#include <set>

#if !wxUSE_WEBREQUEST
    #error "WXSPARKLE_HTTP_WX needs wxWidgets with wxUSE_WEBREQUEST"
#endif

namespace winsparkle
{
namespace http
{

namespace
{

// The backend wxWebSession::GetDefault() uses, unless WXWEBREQUEST_BACKEND
// names another one.
const char *DefaultWxBackend()
{
    wxString env;
    if ( wxGetEnv("WXWEBREQUEST_BACKEND", &env) && !env.empty() )
    {
        if ( env == wxWebSessionBackendCURL )
            return wxWebSessionBackendCURL;
#if wxUSE_WEBREQUEST_WINHTTP
        if ( env == wxWebSessionBackendWinHTTP )
            return wxWebSessionBackendWinHTTP;
#endif
#if wxUSE_WEBREQUEST_URLSESSION
        if ( env == wxWebSessionBackendURLSession )
            return wxWebSessionBackendURLSession;
#endif
    }
#if wxUSE_WEBREQUEST_WINHTTP
    return wxWebSessionBackendWinHTTP;
#elif wxUSE_WEBREQUEST_URLSESSION
    return wxWebSessionBackendURLSession;
#else
    return wxWebSessionBackendCURL;
#endif
}

#if WXSPARKLE_HTTP_CURL && wxCHECK_VERSION(3, 3, 0)
bool IsCurlBackend(const char *backend)
{
    return wxString(backend) == wxWebSessionBackendCURL;
}
#endif

std::string ToStd(const wxString& s)
{
    return std::string(s.utf8_str());
}


// One request, living on the main thread from CallAfter() until its final
// state event. Only the main thread touches it, or the set of live ones.
class WxTransfer : public wxEvtHandler
{
public:
    static std::set<WxTransfer*>& Live()
    {
        static std::set<WxTransfer*> live;
        return live;
    }

    explicit WxTransfer(const std::shared_ptr<TransferRelay>& relay)
        : m_relay(relay)
    {
        Live().insert(this);
        Bind(wxEVT_WEBREQUEST_STATE, &WxTransfer::OnState, this);
        Bind(wxEVT_WEBREQUEST_DATA, &WxTransfer::OnData, this);
    }

    ~WxTransfer() override
    {
        Live().erase(this);
    }

    // Creates and starts the request; on failure, reports it and deletes
    // this.
    void Start(const Request& req)
    {
        wxWebSession& session = wxWebSession::GetDefault();
        if ( !session.IsOpened() )
        {
            Abandon("wxWebRequest could not be initialized.");
            return;
        }

        m_request = session.CreateRequest(this, wxString::FromUTF8(req.url.c_str()));
        if ( !m_request.IsOk() )
        {
            Abandon("wxWebRequest could not create the request.");
            return;
        }

        m_request.SetHeader("User-Agent", wxString::FromUTF8(req.userAgent.c_str()));
        for ( const auto& h : req.headers )
            m_request.SetHeader(wxString::FromUTF8(h.first.c_str()), wxString::FromUTF8(h.second.c_str()));
        if ( req.headOnly )
            m_request.SetMethod("HEAD");

        // pass the data on as it arrives, rather than keeping it all
        m_request.SetStorage(wxWebRequest::Storage_None);

#if wxCHECK_VERSION(3, 3, 0)
        // give up on stalled connections, but allow slow downloads
        m_request.SetTimeouts(30 * 1000, 60 * 1000);

    #if WXSPARKLE_HTTP_CURL
        // wx's libcurl only knows the CA locations it was built with; give
        // it the embedded bundle where there is no system store
        if ( IsCurlBackend(DefaultWxBackend()) )
            CurlConfigureForeignHandle(m_request.GetNativeHandle());
    #endif
#endif

        m_request.Start();
    }

    bool IsFor(const TransferRelay *relay) const
    {
        return m_relay.get() == relay;
    }

    void Cancel()
    {
        if ( m_request.IsOk() )
            m_request.Cancel();
    }

private:
    void Abandon(const std::string& error)
    {
        m_relay->Fail(error);
        DeleteLater();
    }

    void DeleteLater()
    {
        // (not from within one of this object's own event handlers)
        WxTransfer *self = this;
        wxTheApp->CallAfter([self] { delete self; });
    }

    void SendResponse()
    {
        if ( m_relay->HasResponse() )
            return;

        const wxWebResponse response = m_request.GetResponse();
        if ( !response.IsOk() )
            return;

        ResponseInfo info;
        info.status = response.GetStatus();
        info.contentLength = static_cast<long long>(response.GetContentLength());
        info.contentEncoding = ToStd(response.GetHeader("Content-Encoding"));
        info.contentDisposition = ToStd(response.GetHeader("Content-Disposition"));
        info.lastModified = ToStd(response.GetHeader("Last-Modified"));
        info.effectiveUrl = ToStd(response.GetURL());
        m_relay->SetResponse(info);
    }

    void OnData(wxWebRequestEvent& event)
    {
        SendResponse();
        m_relay->AddData(event.GetDataBuffer(), event.GetDataSize());
    }

    void OnState(wxWebRequestEvent& event)
    {
        switch ( event.GetState() )
        {
            case wxWebRequest::State_Idle:
            case wxWebRequest::State_Active:
                return;

            case wxWebRequest::State_Completed:
                SendResponse();
                m_relay->Finish();
                break;

            case wxWebRequest::State_Unauthorized:
            case wxWebRequest::State_Failed:
            {
                // An HTTP error has a response, which BeginResponse() will
                // turn into the right message; anything else is a failure.
                const wxWebResponse response = m_request.GetResponse();
                if ( response.IsOk() && response.GetStatus() >= 400 )
                {
                    SendResponse();
                    m_relay->Finish();
                }
                else
                {
                    wxString error = event.GetErrorDescription();
                    if ( error.empty() )
                        error = "unknown error";
                    m_relay->Fail(ToStd(error));
                }
                break;
            }

            case wxWebRequest::State_Cancelled:
                m_relay->Fail("cancelled");
                break;
        }

        DeleteLater();
    }

    std::shared_ptr<TransferRelay> m_relay;
    wxWebRequest m_request;
};

} // anonymous namespace


bool WxAvailable()
{
    // The request runs on the main thread, which the calling thread waits
    // for: so not from the main thread itself, nor without an event loop.
    return wxTheApp && !wxThread::IsMain() && wxAppConsole::IsMainLoopRunning() &&
           wxWebSession::IsBackendAvailable(DefaultWxBackend());
}


std::string WxDescription()
{
    std::string desc = std::string("wxWebRequest (") + DefaultWxBackend() + ")";
#if WXSPARKLE_HTTP_CURL && wxCHECK_VERSION(3, 3, 0)
    if ( IsCurlBackend(DefaultWxBackend()) )
        desc += ", " + CurlTlsDescription();
#endif
    return desc;
}


void WxPerform(const Request& req)
{
    wxAppConsole *app = wxTheApp;
    if ( !app )
        throw TransferError(req, "wxWidgets isn't running.");

    auto relay = std::make_shared<TransferRelay>();

    // The transfer is only known to the main thread; the worker asks for a
    // cancellation by the relay's address.
    const TransferRelay *key = relay.get();
    app->CallAfter([relay, req]
    {
        WxTransfer *transfer = new WxTransfer(relay);
        transfer->Start(req);
    });

    relay->Run(req, [app, key]
    {
        app->CallAfter([key]
        {
            for ( WxTransfer *t : WxTransfer::Live() )
            {
                if ( t->IsFor(key) )
                    t->Cancel();
            }
        });
    });
}

} // namespace http
} // namespace winsparkle
