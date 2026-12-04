/*
 *  This file is part of wxSparkle, a wxWidgets port of WinSparkle
 *  (https://winsparkle.org)
 *
 *  Copyright (C) 2009-2026 Vaclav Slavik
 *  SPDX-License-Identifier: MIT (see COPYING)
 */

#ifndef _http_h_
#define _http_h_

// The HTTP(S) backends behind DownloadFile(), in the order it tries them:
//
//  - WXSPARKLE_HTTP_WX: wxWebRequest (WinHTTP on Windows, NSURLSession on
//    macOS, libcurl elsewhere), with the OS's certificate store. On macOS it
//    is only used from macOS 13 on: earlier versions' stores lack the roots
//    of current Let's Encrypt chains (ISRG Root X2).
//  - WXSPARKLE_HTTP_NATIVE: wxSparkle's own WinHTTP (Windows) or NSURLSession
//    (macOS) code, for when wxWidgets has no wxWebRequest. On macOS it trusts
//    the embedded CA bundle as well as the system's roots.
//  - WXSPARKLE_HTTP_CURL: libcurl, with whichever TLS library it was built
//    with (see CurlTlsDescription()).
//
// The build decides which are compiled in (WXSPARKLE_HTTP_BACKEND in
// CMakeLists.txt); the first one that is usable at run time is taken.

#include "download.h"

#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifndef WXSPARKLE_HTTP_WX
    #define WXSPARKLE_HTTP_WX 0
#endif
#ifndef WXSPARKLE_HTTP_NATIVE
    #define WXSPARKLE_HTTP_NATIVE 0
#endif
#ifndef WXSPARKLE_HTTP_CURL
    #define WXSPARKLE_HTTP_CURL 0
#endif

#if !WXSPARKLE_HTTP_WX && !WXSPARKLE_HTTP_NATIVE && !WXSPARKLE_HTTP_CURL
    #error "No HTTP backend: define WXSPARKLE_HTTP_WX, _NATIVE or _CURL"
#endif

namespace winsparkle
{

class Thread;

namespace http
{

/// What DownloadFile() was asked to do, in a form every backend can use.
struct Request
{
    std::string url;
    /// Extra headers, User-Agent not included.
    std::vector<std::pair<std::string, std::string>> headers;
    std::string userAgent;
    bool headOnly = false;
    /// Don't let a cache (local or a proxy's) answer the request.
    bool noCache = false;
    IDownloadSink *sink = nullptr;
    Thread *thread = nullptr;

    bool IsHttps() const;
};

/// Metadata of the final response (after any redirects).
struct ResponseInfo
{
    long status = 0;
    long long contentLength = -1;   ///< -1 if unknown
    std::string contentEncoding;
    std::string contentDisposition;
    std::string lastModified;       ///< the raw header value
    std::string effectiveUrl;       ///< empty if unknown
};

/**
    Checks the response and hands its metadata to the sink. Called once,
    before any of the body is given to the sink.

    Throws for HTTP errors (>= 400), for a redirect that wasn't followed, and
    for a redirect from HTTPS to plain HTTP that a backend did follow.
 */
void BeginResponse(const Request& req, const ResponseInfo& info);

/// Gives the sink the response's Last-Modified time, if there is one.
void EndResponse(const Request& req, const ResponseInfo& info);

/// Exception for a transfer that failed (rather than got an HTTP error).
std::runtime_error TransferError(const Request& req, const std::string& why);

// string helpers
bool StartsWithNoCase(const std::string& s, const char *prefix);
std::string Trim(const std::string& s);
std::string ToLower(std::string s);


#if WXSPARKLE_HTTP_WX
/// Whether wxWebRequest can be used here and now.
bool WxAvailable();
void WxPerform(const Request& req);
std::string WxDescription();
#endif

#if WXSPARKLE_HTTP_NATIVE
void NativePerform(const Request& req);
std::string NativeDescription();
#endif

#if defined(__APPLE__)
/// Whether this macOS's certificate store can be relied on (macOS 13+).
bool MacSystemTrustIsCurrent();
#endif

#if WXSPARKLE_HTTP_CURL
void CurlPerform(const Request& req);
/// libcurl's version and the TLS library it uses.
std::string CurlTlsDescription();
/**
    Sets up the certificates of a libcurl handle somebody else made, i.e.
    wxWebRequest's: the embedded bundle where there is no usable system store.
 */
void CurlConfigureForeignHandle(void *curlHandle);
#endif

} // namespace http

} // namespace winsparkle

#endif // _http_h_
