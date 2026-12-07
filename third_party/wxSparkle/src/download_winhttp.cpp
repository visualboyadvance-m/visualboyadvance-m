/*
 *  This file is part of wxSparkle, a wxWidgets port of WinSparkle
 *  (https://winsparkle.org)
 *
 *  Copyright (C) 2009-2026 Vaclav Slavik
 *  SPDX-License-Identifier: MIT (see COPYING)
 */

// The WinHTTP backend (see http.h), for Windows builds whose wxWidgets has
// no wxWebRequest. TLS is Schannel's, and certificates are checked against
// the Windows store, which Windows 7 and later keep up to date themselves.
// (Windows XP's Schannel can't do TLS 1.2: the XP build uses libcurl.)

#include "http.h"

#include "threads.h"
#include "utils.h"

#include <windows.h>
#include <winhttp.h>

#include <string>
#include <vector>

#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
    #define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif
#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2
    #define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 0x00000800
#endif
#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
    #define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 0x00002000
#endif
#ifndef WINHTTP_OPTION_DECOMPRESSION
    #define WINHTTP_OPTION_DECOMPRESSION 118
#endif
#ifndef WINHTTP_DECOMPRESSION_FLAG_ALL
    #define WINHTTP_DECOMPRESSION_FLAG_ALL 0x00000003
#endif

namespace winsparkle
{
namespace http
{

namespace
{

class Handle
{
public:
    explicit Handle(HINTERNET h = nullptr) : m_h(h) {}
    ~Handle() { if ( m_h ) WinHttpCloseHandle(m_h); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;

    operator HINTERNET() const { return m_h; }
    bool operator!() const { return m_h == nullptr; }

private:
    HINTERNET m_h;
};


bool IsWindows8Point1OrGreater()
{
    // Zero-initialize then set the size: a positional initializer would
    // leave wSuiteMask/wProductType/wReserved unmentioned, which
    // -Wmissing-field-initializers (an error under -Werror) rejects.
    OSVERSIONINFOEXW osvi = {};
    osvi.dwOSVersionInfoSize = sizeof(osvi);
    DWORDLONG const mask = VerSetConditionMask(
        VerSetConditionMask(0, VER_MAJORVERSION, VER_GREATER_EQUAL),
        VER_MINORVERSION, VER_GREATER_EQUAL);
    osvi.dwMajorVersion = 6;
    osvi.dwMinorVersion = 3;
    return VerifyVersionInfoW(&osvi, VER_MAJORVERSION | VER_MINORVERSION, mask) != FALSE;
}


std::string ErrorText(DWORD err)
{
    wchar_t *buf = nullptr;
    DWORD len = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_HMODULE |
                               FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                               GetModuleHandleW(L"winhttp.dll"), err, 0,
                               reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    std::string text;
    if ( len && buf )
    {
        std::wstring w(buf, len);
        while ( !w.empty() && (w.back() == L'\r' || w.back() == L'\n' || w.back() == L' ' || w.back() == L'.') )
            w.pop_back();
        text = ToUtf8(w);
    }
    if ( buf )
        LocalFree(buf);

    if ( text.empty() )
        text = "error " + std::to_string(err);
    return text;
}

[[noreturn]] void Fail(const Request& req, const char *what)
{
    const DWORD err = GetLastError();
    throw TransferError(req, std::string(what) + ": " + ErrorText(err) + ".");
}

void CheckTerminate(const Request& req)
{
    if ( req.thread )
        req.thread->CheckShouldTerminate();
}


// A response header, or "" if it isn't there.
std::string QueryHeader(HINTERNET request, DWORD info)
{
    DWORD size = 0;
    WinHttpQueryHeaders(request, info, WINHTTP_HEADER_NAME_BY_INDEX, WINHTTP_NO_OUTPUT_BUFFER, &size, WINHTTP_NO_HEADER_INDEX);
    if ( GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0 )
        return std::string();

    std::vector<wchar_t> buf(size / sizeof(wchar_t) + 1);
    if ( !WinHttpQueryHeaders(request, info, WINHTTP_HEADER_NAME_BY_INDEX, buf.data(), &size, WINHTTP_NO_HEADER_INDEX) )
        return std::string();
    return ToUtf8(std::wstring(buf.data(), size / sizeof(wchar_t)));
}

std::string QueryUrl(HINTERNET request)
{
    DWORD size = 0;
    WinHttpQueryOption(request, WINHTTP_OPTION_URL, nullptr, &size);
    if ( GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0 )
        return std::string();

    std::vector<wchar_t> buf(size / sizeof(wchar_t) + 1);
    if ( !WinHttpQueryOption(request, WINHTTP_OPTION_URL, buf.data(), &size) )
        return std::string();
    return ToUtf8(std::wstring(buf.data(), size / sizeof(wchar_t)));
}

} // anonymous namespace


std::string NativeDescription()
{
    return "WinHTTP, system CA certificates";
}


void NativePerform(const Request& req)
{
    const std::wstring url = FromUtf8(req.url);
    const std::wstring userAgent = FromUtf8(req.userAgent);

    // the system's proxy settings: Windows 8.1 can find them itself
    Handle session(WinHttpOpen(userAgent.c_str(),
                               IsWindows8Point1OrGreater() ? WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
                                                           : WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if ( !session )
        Fail(req, "WinHTTP could not be initialized");

    // TLS 1.2 and 1.3; Windows 7 only knows the former (and only with
    // KB3140245), and Windows before 11 refuses the latter's flag
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    if ( !WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols)) )
    {
        protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
    }

    // give up on stalled connections, but allow slow downloads
    WinHttpSetTimeouts(session, 0, 30 * 1000, 60 * 1000, 60 * 1000);

    // decompress what the server compressed (Windows 8.1 and later)
    DWORD decompression = WINHTTP_DECOMPRESSION_FLAG_ALL;
    WinHttpSetOption(session, WINHTTP_OPTION_DECOMPRESSION, &decompression, sizeof(decompression));

    URL_COMPONENTS parts;
    ZeroMemory(&parts, sizeof(parts));
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = DWORD(-1);
    parts.dwUrlPathLength = DWORD(-1);
    parts.dwExtraInfoLength = DWORD(-1);
    if ( !WinHttpCrackUrl(url.c_str(), 0, 0, &parts) )
        Fail(req, "invalid URL");
    if ( parts.nScheme != INTERNET_SCHEME_HTTP && parts.nScheme != INTERNET_SCHEME_HTTPS )
        throw TransferError(req, "only HTTP(S) URLs are supported.");

    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    if ( parts.lpszExtraInfo )
        path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    if ( path.empty() )
        path = L"/";

    Handle connection(WinHttpConnect(session, host.c_str(), parts.nPort, 0));
    if ( !connection )
        Fail(req, "could not connect");

    DWORD flags = 0;
    if ( parts.nScheme == INTERNET_SCHEME_HTTPS )
        flags |= WINHTTP_FLAG_SECURE;
    if ( req.noCache )
        flags |= WINHTTP_FLAG_REFRESH;

    Handle request(WinHttpOpenRequest(connection, req.headOnly ? L"HEAD" : L"GET", path.c_str(),
                                      nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if ( !request )
        Fail(req, "could not create the request");

    // follow redirects, but never from HTTPS to plain HTTP (the default)
    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects));

    if ( !req.headers.empty() )
    {
        std::wstring headers;
        for ( const auto& h : req.headers )
            headers += FromUtf8(h.first) + L": " + FromUtf8(h.second) + L"\r\n";
        if ( !WinHttpAddRequestHeaders(request, headers.c_str(), DWORD(-1),
                                       WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE) )
        {
            Fail(req, "could not set the request's headers");
        }
    }

    CheckTerminate(req);
    if ( !WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) )
        Fail(req, "could not send the request");
    CheckTerminate(req);
    if ( !WinHttpReceiveResponse(request, nullptr) )
        Fail(req, "no response");
    CheckTerminate(req);

    ResponseInfo info;
    DWORD status = 0, size = sizeof(status);
    if ( WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX) )
    {
        info.status = long(status);
    }
    const std::string length = QueryHeader(request, WINHTTP_QUERY_CONTENT_LENGTH);
    if ( !length.empty() && length.find_first_not_of("0123456789") == std::string::npos && length.size() < 19 )
        info.contentLength = std::stoll(length);
    info.contentEncoding = QueryHeader(request, WINHTTP_QUERY_CONTENT_ENCODING);
    info.contentDisposition = QueryHeader(request, WINHTTP_QUERY_CONTENT_DISPOSITION);
    info.lastModified = QueryHeader(request, WINHTTP_QUERY_LAST_MODIFIED);
    info.effectiveUrl = QueryUrl(request);

    BeginResponse(req, info);

    if ( !req.headOnly )
    {
        std::vector<char> buffer(64 * 1024);
        for ( ;; )
        {
            DWORD read = 0;
            if ( !WinHttpReadData(request, buffer.data(), DWORD(buffer.size()), &read) )
                Fail(req, "the transfer was interrupted");
            if ( read == 0 )
                break;
            req.sink->Add(buffer.data(), read);
            CheckTerminate(req);
        }
    }

    EndResponse(req, info);
}

} // namespace http
} // namespace winsparkle
