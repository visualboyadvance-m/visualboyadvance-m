/*
 *  This file is part of wxSparkle, a wxWidgets port of WinSparkle
 *  (https://winsparkle.org)
 *
 *  Copyright (C) 2009-2026 Vaclav Slavik
 *  SPDX-License-Identifier: MIT (see COPYING)
 */

#include "download.h"

#include "http.h"
#include "error.h"
#include "settings.h"
#include "threads.h"
#include "utils.h"
#include "winsparkle-version.h"

// Generated at build time from cert.pem by cmake/bin2c.cmake:
#include "wxsparkle_cacert.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace winsparkle
{

/*--------------------------------------------------------------------------*
                                helpers
 *--------------------------------------------------------------------------*/

namespace
{

// OS / architecture identification for the User-Agent header
#if defined(_WIN32)
    #define UA_OS "Windows"
#elif defined(__APPLE__)
    #define UA_OS "macOS"
#elif WXSPARKLE_CLASSIC_MAC
    #define UA_OS "Mac OS"
#elif defined(__ANDROID__) || defined(ANDROID)
    #define UA_OS "Android"
#elif defined(__linux__)
    #define UA_OS "Linux"
#elif defined(__FreeBSD__)
    #define UA_OS "FreeBSD"
#else
    #define UA_OS "Unix"
#endif

#if defined(__aarch64__) || defined(_M_ARM64)
    #define UA_ARCH "arm64"
#elif defined(__x86_64__) || defined(_M_X64)
    #define UA_ARCH "x64"
#elif defined(__i386__) || defined(_M_IX86)
    #define UA_ARCH "x86"
#elif defined(__arm__) || defined(_M_ARM)
    #define UA_ARCH "arm"
#elif defined(__riscv) && (__riscv_xlen == 64)
    #define UA_ARCH "riscv64"
#elif defined(__riscv)
    #define UA_ARCH "riscv"
#elif defined(__powerpc64__)
    #define UA_ARCH "ppc64"
#elif defined(__powerpc__) || defined(__ppc__)
    #define UA_ARCH "ppc"
#elif defined(__m68k__)
    #define UA_ARCH "m68k"
#else
    #define UA_ARCH "unknown"
#endif

std::string MakeUserAgent()
{
    std::string userAgent =
        ToUtf8(Settings::GetAppName()) + "/" + ToUtf8(Settings::GetAppVersion()) +
        " WinSparkle/" WIN_SPARKLE_VERSION_STRING " (wxSparkle; " UA_OS "; " UA_ARCH;

#if defined(_WIN32) && !defined(_WIN64)
    // If we're running a 32bit process, check if we're on 64bit Windows OS:
    auto f_IsWow64Process = LOAD_DYNAMIC_FUNC(IsWow64Process, kernel32);
    if( f_IsWow64Process )
    {
        BOOL wow64 = FALSE;
        f_IsWow64Process(GetCurrentProcess(), &wow64);
        if ( wow64 )
            userAgent += "; WOW64";
    }
#endif

    userAgent += ")";
    return userAgent;
}


std::string PercentDecode(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    for ( size_t i = 0; i < s.size(); ++i )
    {
        if ( s[i] == '%' && i + 2 < s.size() &&
             isxdigit(static_cast<unsigned char>(s[i + 1])) &&
             isxdigit(static_cast<unsigned char>(s[i + 2])) )
        {
            out += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
            i += 2;
        }
        else
        {
            out += s[i];
        }
    }
    return out;
}


// Days since 1970-01-01 of a proleptic Gregorian date (Howard Hinnant's
// days_from_civil), so that dates convert to time_t without timegm(), which
// not every platform has, or mktime(), which works in local time.
long long DaysFromCivil(long long y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<long long>(doe) - 719468;
}

} // anonymous namespace


/*--------------------------------------------------------------------------*
                             helpers for testing
 *--------------------------------------------------------------------------*/

namespace detail
{

std::string ParseContentDispositionFilename(const std::string& value)
{
    using http::Trim;
    using http::ToLower;

    // Parameters are separated by ';'. Prefer RFC 5987/6266 "filename*"
    // (e.g. filename*=UTF-8''na%C3%AFve.exe) over plain "filename".
    std::string plain, extended;

    size_t pos = 0;
    while ( pos < value.size() )
    {
        // find the end of this parameter, respecting quoted strings
        size_t end = pos;
        bool inQuotes = false;
        for ( ; end < value.size(); ++end )
        {
            const char c = value[end];
            if ( c == '"' )
                inQuotes = !inQuotes;
            else if ( c == '\\' && inQuotes && end + 1 < value.size() )
                ++end;
            else if ( c == ';' && !inQuotes )
                break;
        }

        const std::string param = Trim(value.substr(pos, end - pos));
        pos = end + 1;

        const size_t eq = param.find('=');
        if ( eq == std::string::npos )
            continue;

        const std::string name = ToLower(Trim(param.substr(0, eq)));
        std::string val = Trim(param.substr(eq + 1));

        if ( name == "filename*" )
        {
            // charset'language'percent-encoded-value
            const size_t q1 = val.find('\'');
            const size_t q2 = (q1 == std::string::npos) ? std::string::npos : val.find('\'', q1 + 1);
            if ( q2 != std::string::npos )
            {
                const std::string charset = ToLower(val.substr(0, q1));
                const std::string decoded = PercentDecode(val.substr(q2 + 1));
                if ( charset == "utf-8" )
                {
                    extended = decoded;
                }
                else // ISO-8859-1 or unknown: convert Latin-1 to UTF-8
                {
                    std::wstring w;
                    for ( unsigned char c : decoded )
                        w += static_cast<wchar_t>(c);
                    extended = ToUtf8(w);
                }
            }
        }
        else if ( name == "filename" )
        {
            if ( val.size() >= 2 && (val.front() == '"' || val.front() == '\'') && val.back() == val.front() )
            {
                const char quote = val.front();
                std::string unq;
                for ( size_t i = 1; i + 1 < val.size(); ++i )
                {
                    if ( val[i] == '\\' && quote == '"' && i + 2 < val.size() )
                        ++i;
                    unq += val[i];
                }
                val = unq;
            }
            plain = val;
        }
    }

    return !extended.empty() ? extended : plain;
}


std::string GetURLFileName(const std::string& url)
{
    std::string path = url;

    // strip fragment and query
    const size_t hash = path.find('#');
    if ( hash != std::string::npos )
        path.erase(hash);
    const size_t query = path.find('?');
    if ( query != std::string::npos )
        path.erase(query);

    // skip scheme://authority
    const size_t scheme = path.find("://");
    if ( scheme != std::string::npos )
    {
        const size_t pathStart = path.find('/', scheme + 3);
        path = (pathStart == std::string::npos) ? std::string() : path.substr(pathStart);
    }

    const size_t lastSlash = path.find_last_of('/');
    const std::string fn = (lastSlash == std::string::npos) ? path : path.substr(lastSlash + 1);
    return PercentDecode(fn);
}


std::wstring SanitizeFileName(const std::wstring& name)
{
    // Never trust the server: use only the last path component and remove
    // characters that are invalid in file names on any supported platform.
    std::wstring fn = name;
    const size_t sep = fn.find_last_of(L"/\\");
    if ( sep != std::wstring::npos )
        fn = fn.substr(sep + 1);

    std::wstring out;
    for ( wchar_t c : fn )
    {
        if ( c < 0x20 || c == 0x7F ||
             c == L':' || c == L'*' || c == L'?' || c == L'"' ||
             c == L'<' || c == L'>' || c == L'|' )
        {
            out += L'_';
        }
        else
        {
            out += c;
        }
    }

    // trailing dots and spaces are problematic on Windows
    while ( !out.empty() && (out.back() == L'.' || out.back() == L' ') )
        out.pop_back();
    // leading dots would make the file hidden (or be "." / "..")
    while ( !out.empty() && out.front() == L'.' )
        out.erase(0, 1);

    if ( out.empty() )
        out = L"update";

    return out;
}


const unsigned char *GetEmbeddedCABundle(size_t *size)
{
    if ( size )
        *size = wxsparkle_cacert_pem_size;
    return wxsparkle_cacert_pem;
}


time_t ParseHttpDate(const std::string& value)
{
    // All three formats are, after turning ',' and '-' into spaces, a series
    // of words: a weekday (ignored), the day, the month's name, the year
    // (two digits in RFC 850), hh:mm:ss, and "GMT" (absent from asctime).
    std::string s = value;
    std::replace(s.begin(), s.end(), ',', ' ');
    std::replace(s.begin(), s.end(), '-', ' ');

    static const char *const months[] =
        { "jan", "feb", "mar", "apr", "may", "jun",
          "jul", "aug", "sep", "oct", "nov", "dec" };

    int day = -1, month = -1, year = -1, hour = -1, minute = -1, second = -1;

    size_t pos = 0;
    while ( pos < s.size() )
    {
        const size_t start = s.find_first_not_of(" \t", pos);
        if ( start == std::string::npos )
            break;
        size_t end = s.find_first_of(" \t", start);
        if ( end == std::string::npos )
            end = s.size();
        const std::string word = s.substr(start, end - start);
        pos = end;

        if ( word.find(':') != std::string::npos )
        {
            int h, m, sec;
            char extra;
            if ( sscanf(word.c_str(), "%d:%d:%d%c", &h, &m, &sec, &extra) != 3 )
                return -1;
            hour = h; minute = m; second = sec;
        }
        else if ( isdigit(static_cast<unsigned char>(word[0])) )
        {
            if ( word.find_first_not_of("0123456789") != std::string::npos || word.size() > 4 )
                return -1;
            const int n = atoi(word.c_str());
            if ( word.size() <= 2 && day < 0 )
                day = n;
            else if ( word.size() == 2 )
                year = n + (n < 70 ? 2000 : 1900); // RFC 9110 5.6.7
            else if ( word.size() == 4 )
                year = n;
            else
                return -1;
        }
        else
        {
            const std::string lower = http::ToLower(word);
            for ( int i = 0; i < 12; ++i )
            {
                if ( lower.compare(0, 3, months[i]) == 0 && lower.size() == 3 )
                    month = i + 1;
            }
            // anything else is the weekday or "GMT"
        }
    }

    if ( day < 1 || day > 31 || month < 1 || year < 1970 ||
         hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 60 )
    {
        return -1;
    }

    const long long t = DaysFromCivil(year, unsigned(month), unsigned(day)) * 86400LL +
                        hour * 3600LL + minute * 60LL + second;
    if ( sizeof(time_t) < 8 && t > 0x7FFFFFFFLL )
        return -1;
    return static_cast<time_t>(t);
}


std::string ActiveTlsBackend(const std::string& sslVersion)
{
    size_t pos = 0;
    while ( pos < sslVersion.size() )
    {
        const size_t start = sslVersion.find_first_not_of(' ', pos);
        if ( start == std::string::npos )
            break;
        size_t end = sslVersion.find(' ', start);
        if ( end == std::string::npos )
            end = sslVersion.size();
        pos = end;

        if ( sslVersion[start] == '(' )
            continue; // compiled in, but not the one in use

        const std::string word = sslVersion.substr(start, end - start);
        return word.substr(0, word.find('/'));
    }
    return std::string();
}

} // namespace detail


/*--------------------------------------------------------------------------*
                          shared by the backends
 *--------------------------------------------------------------------------*/

namespace http
{

bool StartsWithNoCase(const std::string& s, const char *prefix)
{
    const size_t len = strlen(prefix);
    if ( s.size() < len )
        return false;
    for ( size_t i = 0; i < len; ++i )
    {
        if ( tolower(static_cast<unsigned char>(s[i])) != tolower(static_cast<unsigned char>(prefix[i])) )
            return false;
    }
    return true;
}

std::string Trim(const std::string& s)
{
    const size_t start = s.find_first_not_of(" \t\r\n");
    if ( start == std::string::npos )
        return std::string();
    const size_t end = s.find_last_not_of(" \t\r\n");
    return s.substr(start, end - start + 1);
}

std::string ToLower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(tolower(c)); });
    return s;
}


bool Request::IsHttps() const
{
    return StartsWithNoCase(url, "https://");
}


std::runtime_error TransferError(const Request& req, const std::string& why)
{
    return std::runtime_error("Download of " + req.url + " failed: " + why);
}


void BeginResponse(const Request& req, const ResponseInfo& info)
{
    // Every backend follows redirects itself, and not all of them can be
    // told to stay on HTTPS, so check where the request ended up before any
    // of the response is used.
    if ( req.IsHttps() && !info.effectiveUrl.empty() && !StartsWithNoCase(info.effectiveUrl, "https://") )
        throw TransferError(req, "it was redirected to " + info.effectiveUrl + ", which isn't HTTPS.");

    // Check returned status code - we need to detect 404 instead of
    // downloading the human-readable 404 page:
    if ( info.status >= 400 )
    {
        throw std::runtime_error("Update file not found on the server (HTTP " +
                                 std::to_string(info.status) + ").");
    }
    // (a redirect the backend refused to follow)
    if ( info.status >= 300 )
        throw TransferError(req, "the server redirected it (HTTP " + std::to_string(info.status) + ") and the redirect wasn't followed.");

    // Get content length if possible. Note that if the content is compressed,
    // Content-Length is the compressed size and useless for progress reporting.
    if ( info.contentLength >= 0 &&
         (info.contentEncoding.empty() || ToLower(info.contentEncoding) == "identity") )
    {
        req.sink->SetLength(static_cast<size_t>(info.contentLength));
    }

    // Get filename from Content-Disposition, if available, or from the
    // (final, after redirects) URL otherwise:
    std::string filename = detail::ParseContentDispositionFilename(info.contentDisposition);
    if ( filename.empty() && !info.effectiveUrl.empty() )
        filename = detail::GetURLFileName(info.effectiveUrl);
    if ( filename.empty() )
        filename = detail::GetURLFileName(req.url);

    req.sink->SetFilename(detail::SanitizeFileName(FromUtf8(filename)));
}


void EndResponse(const Request& req, const ResponseInfo& info)
{
    if ( info.lastModified.empty() )
        return;
    const time_t t = detail::ParseHttpDate(info.lastModified);
    if ( t >= 0 )
        req.sink->SetFileTime(t);
}

} // namespace http


/*--------------------------------------------------------------------------*
                            choosing a backend
 *--------------------------------------------------------------------------*/

namespace
{

enum class Backend
{
    None,
    Wx,
    Native,
    Curl
};

bool IsUsable(Backend b)
{
    switch ( b )
    {
        case Backend::Wx:
#if WXSPARKLE_HTTP_WX
    #if defined(__APPLE__)
            // (the OS store, which before macOS 13 lacks current roots)
            if ( !http::MacSystemTrustIsCurrent() )
                return false;
    #endif
            return http::WxAvailable();
#else
            return false;
#endif

        case Backend::Native:
            return WXSPARKLE_HTTP_NATIVE != 0;

        case Backend::Curl:
            return WXSPARKLE_HTTP_CURL != 0;

        case Backend::None:
            break;
    }
    return false;
}

Backend ChooseBackend()
{
    // a backend picked for testing, if it's there
    if ( const char *env = getenv("WXSPARKLE_HTTP_BACKEND") )
    {
        const std::string name = http::ToLower(env);
        Backend wanted = Backend::None;
        if ( name == "wx" )
            wanted = Backend::Wx;
        else if ( name == "native" )
            wanted = Backend::Native;
        else if ( name == "curl" )
            wanted = Backend::Curl;

        if ( wanted == Backend::Wx )
        {
#if WXSPARKLE_HTTP_WX
            if ( http::WxAvailable() )
                return wanted;
#endif
        }
        else if ( wanted != Backend::None && IsUsable(wanted) )
        {
            return wanted;
        }
    }

    for ( Backend b : { Backend::Wx, Backend::Native, Backend::Curl } )
    {
        if ( IsUsable(b) )
            return b;
    }
    return Backend::None;
}

} // anonymous namespace


/*--------------------------------------------------------------------------*
                                public functions
 *--------------------------------------------------------------------------*/

std::string GetHttpBackendDescription()
{
    switch ( ChooseBackend() )
    {
#if WXSPARKLE_HTTP_WX
        case Backend::Wx:
            return http::WxDescription();
#endif
#if WXSPARKLE_HTTP_NATIVE
        case Backend::Native:
            return http::NativeDescription();
#endif
#if WXSPARKLE_HTTP_CURL
        case Backend::Curl:
            return http::CurlTlsDescription();
#endif
        default:
            break;
    }
    return "none";
}


void DownloadFile(const std::string& url, IDownloadSink* sink, Thread* onThread, const std::string& headers, int flags)
{
    http::Request req;
    req.url = url;
    req.sink = sink;
    req.thread = onThread;
    req.userAgent = MakeUserAgent();
    req.headOnly = (flags & Download_HeadOnly) != 0;

    // Custom headers, each terminated with "\r\n":
    size_t start = 0;
    while ( start < headers.size() )
    {
        size_t end = headers.find("\r\n", start);
        if ( end == std::string::npos )
            end = headers.size();
        const std::string line = http::Trim(headers.substr(start, end - start));
        start = end + 2;

        const size_t colon = line.find(':');
        if ( colon == std::string::npos || colon == 0 )
            continue;
        req.headers.emplace_back(http::Trim(line.substr(0, colon)), http::Trim(line.substr(colon + 1)));
    }

    // For some requests (appcast feeds), don't even allow proxies to cache,
    // as we need the most up-to-date information.
    if ( flags & Download_BypassProxies )
    {
        req.noCache = true;
        req.headers.emplace_back("Pragma", "no-cache");
        req.headers.emplace_back("Cache-Control", "no-cache");
    }

    switch ( ChooseBackend() )
    {
#if WXSPARKLE_HTTP_WX
        case Backend::Wx:
            http::WxPerform(req);
            return;
#endif
#if WXSPARKLE_HTTP_NATIVE
        case Backend::Native:
            http::NativePerform(req);
            return;
#endif
#if WXSPARKLE_HTTP_CURL
        case Backend::Curl:
            http::CurlPerform(req);
            return;
#endif
        default:
            break;
    }

    throw http::TransferError(req, "no HTTP client is available.");
}

} // namespace winsparkle
