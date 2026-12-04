/*
 *  This file is part of wxSparkle, a wxWidgets port of WinSparkle
 *  (https://winsparkle.org)
 *
 *  Copyright (C) 2009-2026 Vaclav Slavik
 *  SPDX-License-Identifier: MIT (see COPYING)
 */

#ifndef _download_h_
#define _download_h_

#include <string>
#include <cstddef>
#include <ctime>

namespace winsparkle
{

class Thread;

/**
    Abstraction for storing downloaded data.
 */
struct IDownloadSink
{
    virtual ~IDownloadSink() {}

    /**
        Inform the sink of total data size.

        Note that this is not guaranteed to be called.
     */
    virtual void SetLength(size_t len) = 0;

    /**
       Inform the sink of detected filename.

       The filename is guaranteed to be a plain file name, without any
       directory components.
     */
    virtual void SetFilename(const std::wstring& filename) = 0;

    /// Add chunk of downloaded data
    virtual void Add(const void *data, size_t len) = 0;

    /**
       Inform the sink of the resource's modification time (Last-Modified),
       once the transfer is done.

       Only called if the server reported it.
     */
    virtual void SetFileTime(time_t) {}
};

/**
    IDownloadSink imlementation for storing data in a string.
 */
struct StringDownloadSink : public IDownloadSink
{
    virtual void SetLength(size_t) {}

    virtual void SetFilename(const std::wstring&) {}

    virtual void Add(const void *data, size_t len)
    {
        this->data.append(reinterpret_cast<const char*>(data), len);
    }

    virtual void SetFileTime(time_t t) { fileTime = t; }

    /// Downloaded data, as a string.
    std::string data;

    /// The resource's Last-Modified time, or -1 if the server didn't say.
    time_t fileTime = time_t(-1);
};


/// Flags for DownloadFile().
enum DownloadFlag
{
    /// Instruct proxies to pass the request upstream
    Download_BypassProxies = 1,

    /// Only ask for the headers (HEAD request), e.g. for SetFileTime()
    Download_HeadOnly = 2
};

/**
    Downloads a HTTP resource.

    It goes through wxWebRequest, the OS's own HTTP client (WinHTTP or
    NSURLSession) or libcurl, whichever is the first available (see http.h).
    TLS certificates are verified against the OS's store where it can be
    relied on, and otherwise against the CA bundle embedded into the library
    at build time (cert.pem).

    The WXSPARKLE_HTTP_BACKEND environment variable (wx, native or curl)
    picks a backend that is compiled in, for testing.

    Throws on error.

    @param url       URL of the resource to download.
    @param sink      Where to put downloaded data.
    @param onThread  Thread the request runs on.
    @param headers   Extra HTTP headers, each terminated with "\r\n".
    @param flags     Or-combination of DownloadFlag values.
 */
void DownloadFile(const std::string& url, IDownloadSink *sink, Thread *onThread, const std::string &headers = "", int flags = 0);

/// Describes the HTTP backend DownloadFile() would use now, and its TLS.
std::string GetHttpBackendDescription();


/// Helpers exposed for unit testing.
namespace detail
{

/// Extracts the file name from a Content-Disposition header value (UTF-8).
/// Returns an empty string if there is no file name.
std::string ParseContentDispositionFilename(const std::string& value);

/// Extracts the (unescaped) file name from the path component of a URL (UTF-8).
std::string GetURLFileName(const std::string& url);

/// Makes the file name safe to use as a plain file name in a directory.
std::wstring SanitizeFileName(const std::wstring& name);

/// Returns the embedded CA bundle (PEM) and its size.
const unsigned char *GetEmbeddedCABundle(size_t *size);

/// Parses an HTTP date (RFC 9110: IMF-fixdate, RFC 850 or asctime format).
/// Returns -1 if it can't.
time_t ParseHttpDate(const std::string& value);

/// The TLS library libcurl uses, from curl_version_info()'s ssl_version
/// ("OpenSSL/3.4.0" -> "OpenSSL"). In a build with several, the ones not in
/// use are in parentheses: "(OpenSSL/3.4.0) Schannel" -> "Schannel".
std::string ActiveTlsBackend(const std::string& sslVersion);

} // namespace detail

} // namespace winsparkle

#endif // _download_h_
