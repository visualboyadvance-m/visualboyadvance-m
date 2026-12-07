/*
 *  This file is part of wxSparkle, a wxWidgets port of WinSparkle
 *  (https://winsparkle.org)
 *
 *  Copyright (C) 2009-2026 Vaclav Slavik
 *  SPDX-License-Identifier: MIT (see COPYING)
 */

// The libcurl backend (see http.h).
//
// libcurl may have been built with any of its TLS libraries; which one is in
// use is read from curl_version_info() at run time, and decides where the
// certificates that servers are checked against come from:
//
//  - Schannel (Windows) and Secure Transport (macOS) use the OS's store,
//    unless it can't be relied on there (before Windows 7 and macOS 13),
//    when they get the embedded bundle (cert.pem) instead;
//  - OpenSSL and the others use the system's store where there is one: the
//    CA file or directory libcurl was set up with, else the distribution's
//    (/etc/ssl/..., /etc/pki/...); and the embedded bundle where there is
//    none (Windows, macOS, Android).

#include "http.h"

#include "error.h"
#include "platform.h"
#include "threads.h"
#include "utils.h"

// Generated at build time from cert.pem by cmake/bin2c.cmake:
#include "wxsparkle_cacert.h"

#include <curl/curl.h>

#if WXSPARKLE_CLASSIC_MAC
    #include <pthread.h>
    #include <sys/socket.h> // libmactcp's, for mactcp_set_idle_func()
    // (Retro68's libcurl always uses OpenSSL)
    #include <openssl/err.h>
    #include <openssl/pem.h>
    #include <openssl/ssl.h>
    #include <openssl/x509.h>
#endif

#if !defined(_WIN32) && !defined(__APPLE__) && !WXSPARKLE_CLASSIC_MAC
    #include <sys/stat.h>
#endif

#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <string>

#if LIBCURL_VERSION_NUM < 0x074D00
    #error "libcurl >= 7.77.0 is required (for CURLOPT_CAINFO_BLOB)"
#endif

namespace winsparkle
{
namespace http
{

namespace
{

CriticalSection g_curlInitCS;
bool g_curlInitialized = false;

#if WXSPARKLE_CLASSIC_MAC

// Threads are cooperative on classic Mac OS: while a transfer waits for the
// network, other threads -- in particular the main one running the UI --
// only get to run if the waiting thread yields. libmactcp calls an idle
// function while waiting, which does this; it also cancels the wait if the
// thread doing the transfer is asked to terminate.

pthread_key_t g_transferThreadKey;      // Thread* doing a transfer
mactcp_idle_func g_prevMacTcpIdle = NULL;

int MacTcpIdle()
{
    // the default one calls SystemTask(); chain to it
    int rc = g_prevMacTcpIdle ? g_prevMacTcpIdle() : 0;

    sched_yield();

    Thread *thread = static_cast<Thread*>(pthread_getspecific(g_transferThreadKey));
    if ( thread && thread->IsTerminationRequested() )
        rc = 1; // cancel the wait

    return rc;
}

// Associates the transfer with the current (OS) thread for MacTcpIdle().
class TransferThreadSetter
{
public:
    explicit TransferThreadSetter(Thread *thread)
    {
        pthread_setspecific(g_transferThreadKey, thread);
    }

    ~TransferThreadSetter()
    {
        pthread_setspecific(g_transferThreadKey, NULL);
    }

    TransferThreadSetter(const TransferThreadSetter&) = delete;
    TransferThreadSetter& operator=(const TransferThreadSetter&) = delete;
};

// Parsing the embedded CA bundle (~150 certificates) is very slow on classic
// Macs: it takes many seconds even on fast ones. libcurl would do it for
// every transfer, after connecting but before starting the TLS handshake,
// so servers drop the idle connection in the meantime (and, threads being
// cooperative, nothing else could run while it's parsed). Instead, parse it
// once, before connecting and yielding to other threads after every
// certificate, and give the resulting store to libcurl's SSL_CTX.

CriticalSection g_caStoreCS;
X509_STORE *g_caStore = NULL;

X509_STORE *GetCAStore(Thread *thread)
{
    CriticalSectionLocker lock(g_caStoreCS);
    if ( g_caStore )
        return g_caStore;

    X509_STORE *store = X509_STORE_new();
    BIO *bio = BIO_new_mem_buf(wxsparkle_cacert_pem, int(wxsparkle_cacert_pem_size));
    if ( !store || !bio )
    {
        X509_STORE_free(store);
        BIO_free(bio);
        throw std::runtime_error("Out of memory");
    }

    int count = 0;
    bool cancelled = false;
    while ( X509 *cert = PEM_read_bio_X509(bio, NULL, NULL, NULL) )
    {
        if ( X509_STORE_add_cert(store, cert) )
            count++;
        X509_free(cert);

        sched_yield();
        if ( thread && thread->IsTerminationRequested() )
        {
            cancelled = true;
            break;
        }
    }
    ERR_clear_error(); // (end of data is reported as an error)
    BIO_free(bio);

    if ( cancelled || count == 0 )
    {
        X509_STORE_free(store);
        if ( cancelled )
            throw Thread::TerminateThreadException();
        throw std::runtime_error("Failed to load the CA certificates");
    }

    g_caStore = store; // kept for the lifetime of the process
    return store;
}

CURLcode SetCAStoreCallback(CURL *, void *sslctx, void *store)
{
    // (takes a reference to the store)
    SSL_CTX_set1_cert_store(static_cast<SSL_CTX*>(sslctx), static_cast<X509_STORE*>(store));
    return CURLE_OK;
}

#endif // WXSPARKLE_CLASSIC_MAC

void EnsureCurlInitialized()
{
    CriticalSectionLocker lock(g_curlInitCS);
    if ( g_curlInitialized )
        return;

#if WXSPARKLE_CLASSIC_MAC
    const int err = pthread_key_create(&g_transferThreadKey, NULL);
    if ( err )
        throw std::runtime_error(std::string("Failed to initialize networking: ") + strerror(err));
    g_prevMacTcpIdle = mactcp_set_idle_func(&MacTcpIdle);
#endif

    const CURLcode rc = curl_global_init(CURL_GLOBAL_DEFAULT);
    if ( rc != CURLE_OK )
        throw std::runtime_error(std::string("Failed to initialize libcurl: ") + curl_easy_strerror(rc));
    g_curlInitialized = true;
}


/*--------------------------------------------------------------------------*
                        TLS library and certificates
 *--------------------------------------------------------------------------*/

#ifdef _WIN32
bool IsWindows7OrGreater()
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
    osvi.dwMinorVersion = 1;
    return VerifyVersionInfoW(&osvi, VER_MAJORVERSION | VER_MINORVERSION, mask) != FALSE;
}
#endif

#if !defined(_WIN32) && !defined(__APPLE__) && !WXSPARKLE_CLASSIC_MAC \
    && !defined(__ANDROID__) && !defined(ANDROID)
bool PathExists(const char *path, bool dir)
{
    struct stat st;
    if ( !path || !*path || stat(path, &st) != 0 )
        return false;
    return dir ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode);
}

#endif

struct TlsInfo
{
    std::string library;    // e.g. "OpenSSL/3.4.0"
    bool useBundle = true;  // the embedded bundle rather than a system store
    // The system store, where libcurl wasn't set up with one and it had to
    // be found (empty: libcurl's own CA file and directory are used).
    std::string systemCaFile, systemCaDir;
};

#if !defined(_WIN32) && !defined(__APPLE__) && !WXSPARKLE_CLASSIC_MAC
// Finds the system's certificate store: libcurl's configured CA file or
// directory if it is there, else the distribution's. (Some distributions,
// openSUSE for one, build libcurl with neither and let OpenSSL use its own
// default paths, which libcurl can't report; and a libcurl built elsewhere
// may point at a path this system doesn't have.) Returns false if there is
// none.
bool FindSystemStore(TlsInfo& info)
{
#if defined(__ANDROID__) || defined(ANDROID)
    // (the system's store isn't in a format libcurl can read)
    (void)info;
    return false;
#else
  #if LIBCURL_VERSION_NUM >= 0x075400 // 7.84.0: CURLINFO_CAINFO
    {
        std::unique_ptr<CURL, void(*)(CURL*)> h(curl_easy_init(), curl_easy_cleanup);
        if ( !h )
            return true; // (assume a normal install)

        char *path = nullptr;
        const CURLcode rcFile = curl_easy_getinfo(h.get(), CURLINFO_CAINFO, &path);
        if ( rcFile == CURLE_OK && PathExists(path, false) )
            return true;
        path = nullptr;
        const CURLcode rcDir = curl_easy_getinfo(h.get(), CURLINFO_CAPATH, &path);
        if ( rcDir == CURLE_OK && PathExists(path, true) )
            return true;
    }
  #endif

    // as OpenSSL (and libcurl's own CA fallback) would take them
    const char *envFile = getenv("SSL_CERT_FILE");
    if ( PathExists(envFile, false) )
    {
        info.systemCaFile = envFile;
        return true;
    }
    const char *envDir = getenv("SSL_CERT_DIR");
    if ( PathExists(envDir, true) )
    {
        info.systemCaDir = envDir;
        return true;
    }

    static const char *const files[] =
    {
        "/etc/ssl/certs/ca-certificates.crt",                // Debian, Ubuntu, Arch, Gentoo
        "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem", // Fedora, RHEL
        "/etc/pki/tls/certs/ca-bundle.crt",                  // older Fedora, RHEL
        "/etc/ssl/ca-bundle.pem",                            // openSUSE
        "/var/lib/ca-certificates/ca-bundle.pem",            // openSUSE
        "/etc/pki/tls/cacert.pem",                           // OpenELEC
        "/etc/ssl/cert.pem",                                 // Alpine, the BSDs
        "/usr/local/share/certs/ca-root-nss.crt",            // FreeBSD
        "/usr/local/etc/ssl/cert.pem",                       // FreeBSD ports
    };
    for ( const char *f : files )
    {
        if ( PathExists(f, false) )
        {
            info.systemCaFile = f;
            return true;
        }
    }
    if ( PathExists("/etc/ssl/certs", true) )
    {
        info.systemCaDir = "/etc/ssl/certs";
        return true;
    }
    return false;
#endif
}
#endif

TlsInfo DetectTls()
{
    const curl_version_info_data *vi = curl_version_info(CURLVERSION_NOW);
    const std::string sslVersion = (vi && vi->ssl_version) ? vi->ssl_version : "";

    TlsInfo info;
    const std::string name = detail::ActiveTlsBackend(sslVersion);
    // (the version too, for describing it)
    const size_t at = sslVersion.find(name);
    if ( !name.empty() && at != std::string::npos )
    {
        const size_t end = sslVersion.find(' ', at);
        info.library = sslVersion.substr(at, end == std::string::npos ? std::string::npos : end - at);
    }
    else
    {
        info.library = name.empty() ? "no TLS" : name;
    }

    const std::string lower = ToLower(name);

#if WXSPARKLE_CLASSIC_MAC
    info.useBundle = true;
#elif defined(_WIN32)
    if ( lower == "schannel" )
        info.useBundle = !IsWindows7OrGreater();
    else
        info.useBundle = true; // OpenSSL & co. don't read the Windows store
#elif defined(__APPLE__)
    if ( lower == "securetransport" )
        info.useBundle = !MacSystemTrustIsCurrent();
    else
        info.useBundle = true; // a store that comes with the OS, or none
#else
    info.useBundle = !FindSystemStore(info);
#endif

    return info;
}

const TlsInfo& GetTls()
{
    // (called after EnsureCurlInitialized(), which selects the TLS library)
    static const TlsInfo info = DetectTls();
    return info;
}

// Points a handle at the certificates to check servers against: the
// system's store that had to be found, or the embedded bundle. Returns false
// if libcurl's TLS library can't take the bundle.
bool ApplyCertificates(CURL *c, Thread *thread)
{
    const TlsInfo& tls = GetTls();
    if ( !tls.useBundle )
    {
        if ( !tls.systemCaFile.empty() )
            curl_easy_setopt(c, CURLOPT_CAINFO, tls.systemCaFile.c_str());
        if ( !tls.systemCaDir.empty() )
            curl_easy_setopt(c, CURLOPT_CAPATH, tls.systemCaDir.c_str());
        return true;
    }

#if WXSPARKLE_CLASSIC_MAC
    // (see GetCAStore(); only needed for HTTPS, but redirects may lead there)
    if ( curl_easy_setopt(c, CURLOPT_SSL_CTX_FUNCTION, &SetCAStoreCallback) != CURLE_OK ||
         curl_easy_setopt(c, CURLOPT_SSL_CTX_DATA, GetCAStore(thread)) != CURLE_OK )
    {
        return false;
    }
#else
    (void)thread;
    curl_blob caBlob;
    caBlob.data = const_cast<unsigned char*>(wxsparkle_cacert_pem);
    caBlob.len = wxsparkle_cacert_pem_size;
    caBlob.flags = CURL_BLOB_NOCOPY; // (static data)
    if ( curl_easy_setopt(c, CURLOPT_CAINFO_BLOB, &caBlob) != CURLE_OK )
        return false;
#endif

    // only the bundle: no CA file or directory configured into libcurl
    curl_easy_setopt(c, CURLOPT_CAINFO, static_cast<char*>(nullptr));
    curl_easy_setopt(c, CURLOPT_CAPATH, static_cast<char*>(nullptr));
#if defined(WXSPARKLE_TRUST_NATIVE_CA) && defined(CURLSSLOPT_NATIVE_CA)
    // additionally trust the operating system's certificate store
    curl_easy_setopt(c, CURLOPT_SSL_OPTIONS, long(CURLSSLOPT_NATIVE_CA));
#endif
    return true;
}


/*--------------------------------------------------------------------------*
                                transfers
 *--------------------------------------------------------------------------*/

struct CurlEasyDeleter
{
    void operator()(CURL *c) const { curl_easy_cleanup(c); }
};

struct CurlSlistDeleter
{
    void operator()(curl_slist *l) const { curl_slist_free_all(l); }
};


// State shared by the libcurl callbacks of a single transfer.
struct TransferContext
{
    CURL               *curl = nullptr;
    const Request      *req = nullptr;

    // headers of the *last* response (redirects reset them)
    ResponseInfo        info;

    bool                headersProcessed = false;
    std::exception_ptr  error;
};


// Called once, before the first chunk of data (or after the transfer, if
// there was no body), to pass response metadata to the sink.
void ProcessResponseHeaders(TransferContext& ctx)
{
    ctx.headersProcessed = true;

    curl_easy_getinfo(ctx.curl, CURLINFO_RESPONSE_CODE, &ctx.info.status);

    curl_off_t contentLength = -1;
    if ( curl_easy_getinfo(ctx.curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &contentLength) == CURLE_OK )
        ctx.info.contentLength = static_cast<long long>(contentLength);

    char *effectiveUrl = nullptr;
    if ( curl_easy_getinfo(ctx.curl, CURLINFO_EFFECTIVE_URL, &effectiveUrl) == CURLE_OK && effectiveUrl )
        ctx.info.effectiveUrl = effectiveUrl;

    BeginResponse(*ctx.req, ctx.info);
}


extern "C" size_t CurlHeaderCallback(char *buffer, size_t size, size_t nitems, void *userdata)
{
    TransferContext& ctx = *static_cast<TransferContext*>(userdata);
    const size_t len = size * nitems;

    try
    {
        const std::string line(buffer, len);

        auto value = [&line](const char *name)
        {
            return Trim(line.substr(strlen(name)));
        };

        if ( StartsWithNoCase(line, "HTTP/") )
        {
            // new response (e.g. after a redirect): forget previous headers
            ctx.info = ResponseInfo();
        }
        else if ( StartsWithNoCase(line, "Content-Disposition:") )
        {
            ctx.info.contentDisposition = value("Content-Disposition:");
        }
        else if ( StartsWithNoCase(line, "Content-Encoding:") )
        {
            ctx.info.contentEncoding = value("Content-Encoding:");
        }
        else if ( StartsWithNoCase(line, "Last-Modified:") )
        {
            ctx.info.lastModified = value("Last-Modified:");
        }
    }
    catch ( ... )
    {
        ctx.error = std::current_exception();
        return 0; // abort the transfer
    }

    return len;
}


extern "C" size_t CurlWriteCallback(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    TransferContext& ctx = *static_cast<TransferContext*>(userdata);
    const size_t len = size * nmemb;

    try
    {
        if ( !ctx.headersProcessed )
            ProcessResponseHeaders(ctx);

        if ( len )
            ctx.req->sink->Add(ptr, len);
    }
    catch ( ... )
    {
        ctx.error = std::current_exception();
#ifdef CURL_WRITEFUNC_ERROR
        return CURL_WRITEFUNC_ERROR;
#else
        return len ? 0 : 1; // anything != len aborts the transfer
#endif
    }

    return len;
}


extern "C" int CurlProgressCallback(void *clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    TransferContext& ctx = *static_cast<TransferContext*>(clientp);

    // abort the transfer if the thread was asked to terminate
    if ( ctx.req->thread && ctx.req->thread->IsTerminationRequested() )
        return 1;

    return 0;
}


void SetOpt(CURLcode rc, const char *what)
{
    if ( rc != CURLE_OK )
    {
        throw std::runtime_error(std::string("Failed to set libcurl option ") + what +
                                 ": " + curl_easy_strerror(rc));
    }
}

#define SET_CURL_OPT(curl, opt, val) SetOpt(curl_easy_setopt(curl, opt, val), #opt)

} // anonymous namespace


std::string CurlTlsDescription()
{
    EnsureCurlInitialized();
    const TlsInfo& tls = GetTls();
    std::string desc = std::string("libcurl ") + curl_version_info(CURLVERSION_NOW)->version +
                       " with " + tls.library;
    if ( tls.useBundle )
        desc += ", embedded CA certificates";
    else if ( !tls.systemCaFile.empty() )
        desc += ", system CA certificates (" + tls.systemCaFile + ")";
    else if ( !tls.systemCaDir.empty() )
        desc += ", system CA certificates (" + tls.systemCaDir + ")";
    else
        desc += ", system CA certificates";
    return desc;
}


void CurlConfigureForeignHandle(void *curlHandle)
{
    if ( !curlHandle )
        return;
    EnsureCurlInitialized();
    // (if this fails, the handle keeps libcurl's defaults: the best there is)
    ApplyCertificates(static_cast<CURL*>(curlHandle), nullptr);
}


void CurlPerform(const Request& req)
{
    EnsureCurlInitialized();

#if WXSPARKLE_CLASSIC_MAC
    TransferThreadSetter transferThread(req.thread);
#endif

    std::unique_ptr<CURL, CurlEasyDeleter> curl(curl_easy_init());
    if ( !curl )
        throw std::runtime_error("Failed to create libcurl handle");

    CURL *c = curl.get();

    TransferContext ctx;
    ctx.curl = c;
    ctx.req = &req;

    curl_slist *rawHeaders = nullptr;
    std::unique_ptr<curl_slist, CurlSlistDeleter> headerList;
    for ( const auto& h : req.headers )
    {
        curl_slist *l = curl_slist_append(rawHeaders, (h.first + ": " + h.second).c_str());
        if ( !l )
            throw std::runtime_error("Out of memory");
        rawHeaders = l;
        headerList.release();
        headerList.reset(rawHeaders);
    }

    char errorBuffer[CURL_ERROR_SIZE];
    errorBuffer[0] = '\0';

    SET_CURL_OPT(c, CURLOPT_URL, req.url.c_str());
    SET_CURL_OPT(c, CURLOPT_ERRORBUFFER, errorBuffer);
    SET_CURL_OPT(c, CURLOPT_USERAGENT, req.userAgent.c_str());
    if ( rawHeaders )
        SET_CURL_OPT(c, CURLOPT_HTTPHEADER, rawHeaders);
    SET_CURL_OPT(c, CURLOPT_NOSIGNAL, 1L);

    // only HTTP(S) is allowed; never follow redirects from HTTPS to plain HTTP
    const bool isHttps = req.IsHttps();
#if LIBCURL_VERSION_NUM >= 0x075500
    SET_CURL_OPT(c, CURLOPT_PROTOCOLS_STR, "http,https");
    SET_CURL_OPT(c, CURLOPT_REDIR_PROTOCOLS_STR, isHttps ? "https" : "http,https");
#else
    SET_CURL_OPT(c, CURLOPT_PROTOCOLS, long(CURLPROTO_HTTP | CURLPROTO_HTTPS));
    SET_CURL_OPT(c, CURLOPT_REDIR_PROTOCOLS, isHttps ? long(CURLPROTO_HTTPS) : long(CURLPROTO_HTTP | CURLPROTO_HTTPS));
#endif
    SET_CURL_OPT(c, CURLOPT_FOLLOWLOCATION, 1L);
    SET_CURL_OPT(c, CURLOPT_MAXREDIRS, 10L);

    // transparently decompress any encoding supported by libcurl
    SET_CURL_OPT(c, CURLOPT_ACCEPT_ENCODING, "");
    // prefer HTTP/2 over TLS when available (ignored if unsupported)
    curl_easy_setopt(c, CURLOPT_HTTP_VERSION, long(CURL_HTTP_VERSION_2TLS));

    // timeouts: give up on stalled connections, but allow slow downloads
    SET_CURL_OPT(c, CURLOPT_CONNECTTIMEOUT, 30L);
    SET_CURL_OPT(c, CURLOPT_LOW_SPEED_LIMIT, 1L);
    SET_CURL_OPT(c, CURLOPT_LOW_SPEED_TIME, 60L);

    // TLS: verify the server, against the system's or the embedded CAs
    SET_CURL_OPT(c, CURLOPT_SSL_VERIFYPEER, 1L);
    SET_CURL_OPT(c, CURLOPT_SSL_VERIFYHOST, 2L);
    if ( !ApplyCertificates(c, req.thread) )
    {
        throw std::runtime_error("libcurl's TLS library (" + GetTls().library +
                                 ") can't use the embedded CA certificates, and "
                                 "there are no others to verify servers with.");
    }

    // fail on HTTP errors >= 400 instead of downloading error pages
    SET_CURL_OPT(c, CURLOPT_FAILONERROR, 1L);

    // callbacks
    SET_CURL_OPT(c, CURLOPT_HEADERFUNCTION, &CurlHeaderCallback);
    SET_CURL_OPT(c, CURLOPT_HEADERDATA, &ctx);
    SET_CURL_OPT(c, CURLOPT_WRITEFUNCTION, &CurlWriteCallback);
    SET_CURL_OPT(c, CURLOPT_WRITEDATA, &ctx);
    SET_CURL_OPT(c, CURLOPT_XFERINFOFUNCTION, &CurlProgressCallback);
    SET_CURL_OPT(c, CURLOPT_XFERINFODATA, &ctx);
    SET_CURL_OPT(c, CURLOPT_NOPROGRESS, 0L);

    if ( req.headOnly )
        SET_CURL_OPT(c, CURLOPT_NOBODY, 1L);

    const CURLcode rc = curl_easy_perform(c);

    // errors thrown from our callbacks (including thread termination) take
    // precedence over libcurl's own error reporting
    if ( ctx.error )
        std::rethrow_exception(ctx.error);

    if ( req.thread )
        req.thread->CheckShouldTerminate();

    if ( rc == CURLE_HTTP_RETURNED_ERROR )
    {
        long statusCode = 0;
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &statusCode);
        throw std::runtime_error("Update file not found on the server (HTTP " +
                                 std::to_string(statusCode) + ").");
    }

    if ( rc != CURLE_OK )
        throw TransferError(req, errorBuffer[0] ? errorBuffer : curl_easy_strerror(rc));

    // empty response body: the write callback was never called
    if ( !ctx.headersProcessed )
        ProcessResponseHeaders(ctx);

    EndResponse(req, ctx.info);
}

} // namespace http
} // namespace winsparkle
