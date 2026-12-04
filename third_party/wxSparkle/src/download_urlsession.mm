/*
 *  This file is part of wxSparkle, a wxWidgets port of WinSparkle
 *  (https://winsparkle.org)
 *
 *  Copyright (C) 2009-2026 Vaclav Slavik
 *  SPDX-License-Identifier: MIT (see COPYING)
 */

// The NSURLSession backend (see http.h), used before macOS 13 and where
// wxWidgets has no wxWebRequest. Before macOS 13 the system's certificate
// store lacks the roots of current Let's Encrypt chains (ISRG Root X2), so
// there the embedded bundle (cert.pem) is trusted as well as the system's
// roots, which wxWebRequest has no way to ask for.
//
// (Compiled on every macOS build: MacSystemTrustIsCurrent() is used by the
// other backends too.)

#include "http.h"

#import <Foundation/Foundation.h>
#import <Security/Security.h>

namespace winsparkle
{
namespace http
{

bool MacSystemTrustIsCurrent()
{
    static const bool current = []
    {
        NSOperatingSystemVersion v = { 13, 0, 0 };
        return [[NSProcessInfo processInfo] isOperatingSystemAtLeastVersion:v] ? true : false;
    }();
    return current;
}

} // namespace http
} // namespace winsparkle


#if WXSPARKLE_HTTP_NATIVE

#include "download_relay.h"

// Generated at build time from cert.pem by cmake/bin2c.cmake:
#include "wxsparkle_cacert.h"

#include <exception>
#include <memory>
#include <string>

namespace
{

// The embedded bundle's certificates; parsed once, kept for the process's
// lifetime.
CFArrayRef BundleCertificates()
{
    static CFArrayRef certs = []() -> CFArrayRef
    {
        @autoreleasepool
        {
            CFMutableArrayRef array = CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
            const std::string pem(reinterpret_cast<const char*>(wxsparkle_cacert_pem), wxsparkle_cacert_pem_size);
            static const char begin[] = "-----BEGIN CERTIFICATE-----";
            static const char end[] = "-----END CERTIFICATE-----";

            size_t pos = 0;
            for ( ;; )
            {
                const size_t b = pem.find(begin, pos);
                if ( b == std::string::npos )
                    break;
                const size_t e = pem.find(end, b);
                if ( e == std::string::npos )
                    break;
                pos = e + sizeof(end) - 1;

                const size_t body = b + sizeof(begin) - 1;
                NSString *base64 = [[NSString alloc] initWithBytes:pem.data() + body
                                                            length:e - body
                                                          encoding:NSASCIIStringEncoding];
                NSData *der = [[NSData alloc] initWithBase64EncodedString:base64
                                                                  options:NSDataBase64DecodingIgnoreUnknownCharacters];
                [base64 release];
                if ( der )
                {
                    SecCertificateRef cert = SecCertificateCreateWithData(kCFAllocatorDefault, (CFDataRef)der);
                    if ( cert )
                    {
                        CFArrayAppendValue(array, cert);
                        CFRelease(cert);
                    }
                    [der release];
                }
            }

            if ( CFArrayGetCount(array) == 0 )
            {
                CFRelease(array);
                return nullptr;
            }
            return array;
        }
    }();
    return certs;
}

bool EvaluateTrust(SecTrustRef trust, std::string& error)
{
    if ( @available(macOS 10.14, *) )
    {
        CFErrorRef err = nullptr;
        const bool ok = SecTrustEvaluateWithError(trust, &err);
        if ( err )
        {
            if ( CFStringRef desc = CFErrorCopyDescription(err) )
            {
                error = [(NSString*)desc UTF8String];
                CFRelease(desc);
            }
            CFRelease(err);
        }
        return ok;
    }

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    SecTrustResultType result = kSecTrustResultInvalid;
    const bool ok = SecTrustEvaluate(trust, &result) == errSecSuccess &&
                    (result == kSecTrustResultUnspecified || result == kSecTrustResultProceed);
#pragma clang diagnostic pop
    if ( !ok )
        error = "the server's certificate isn't trusted";
    return ok;
}

std::string HeaderValue(NSHTTPURLResponse *response, NSString *name)
{
    // (allHeaderFields' keys aren't reliably capitalized one way)
    NSDictionary *fields = [response allHeaderFields];
    for ( id key in fields )
    {
        if ( [key isKindOfClass:[NSString class]] &&
             [(NSString*)key caseInsensitiveCompare:name] == NSOrderedSame )
        {
            id value = [fields objectForKey:key];
            if ( [value isKindOfClass:[NSString class]] )
                return [(NSString*)value UTF8String];
        }
    }
    return std::string();
}

} // anonymous namespace


@interface WXSparkleURLSessionDelegate : NSObject <NSURLSessionDataDelegate>
{
@public
    std::shared_ptr<winsparkle::http::TransferRelay> relay;
    bool httpsOnly;
    bool trustBundle;
    std::string tlsError; // only touched on the session's delegate queue
}
@end

@implementation WXSparkleURLSessionDelegate

- (void)URLSession:(NSURLSession *)session
    didReceiveChallenge:(NSURLAuthenticationChallenge *)challenge
      completionHandler:(void (^)(NSURLSessionAuthChallengeDisposition, NSURLCredential *))completionHandler
{
    NSURLProtectionSpace *space = [challenge protectionSpace];
    if ( !trustBundle ||
         ![[space authenticationMethod] isEqualToString:NSURLAuthenticationMethodServerTrust] )
    {
        completionHandler(NSURLSessionAuthChallengePerformDefaultHandling, nil);
        return;
    }

    // the system's roots and the embedded ones
    SecTrustRef trust = [space serverTrust];
    if ( CFArrayRef anchors = BundleCertificates() )
    {
        SecTrustSetAnchorCertificates(trust, anchors);
        SecTrustSetAnchorCertificatesOnly(trust, false);
    }

    std::string error;
    if ( EvaluateTrust(trust, error) )
    {
        completionHandler(NSURLSessionAuthChallengeUseCredential, [NSURLCredential credentialForTrust:trust]);
    }
    else
    {
        tlsError = "the certificate of " + std::string([[space host] UTF8String]) +
                   " isn't trusted" + (error.empty() ? std::string() : " (" + error + ")");
        completionHandler(NSURLSessionAuthChallengeCancelAuthenticationChallenge, nil);
    }
}

- (void)URLSession:(NSURLSession *)session
              task:(NSURLSessionTask *)task
willPerformHTTPRedirection:(NSHTTPURLResponse *)response
        newRequest:(NSURLRequest *)request
 completionHandler:(void (^)(NSURLRequest *))completionHandler
{
    // never from HTTPS to plain HTTP: the redirect response becomes the
    // final one, which BeginResponse() rejects
    if ( httpsOnly && [[[request URL] scheme] caseInsensitiveCompare:@"https"] != NSOrderedSame )
        completionHandler(nil);
    else
        completionHandler(request);
}

- (void)URLSession:(NSURLSession *)session
          dataTask:(NSURLSessionDataTask *)dataTask
didReceiveResponse:(NSURLResponse *)response
 completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler
{
    winsparkle::http::ResponseInfo info;
    info.contentLength = [response expectedContentLength]; // (-1 if unknown)
    if ( NSString *url = [[response URL] absoluteString] )
        info.effectiveUrl = [url UTF8String];
    if ( [response isKindOfClass:[NSHTTPURLResponse class]] )
    {
        NSHTTPURLResponse *http = (NSHTTPURLResponse*)response;
        info.status = long([http statusCode]);
        info.contentEncoding = HeaderValue(http, @"Content-Encoding");
        info.contentDisposition = HeaderValue(http, @"Content-Disposition");
        info.lastModified = HeaderValue(http, @"Last-Modified");
    }
    relay->SetResponse(info);
    completionHandler(NSURLSessionResponseAllow);
}

- (void)URLSession:(NSURLSession *)session
          dataTask:(NSURLSessionDataTask *)dataTask
    didReceiveData:(NSData *)data
{
    [data enumerateByteRangesUsingBlock:^(const void *bytes, NSRange range, BOOL *)
    {
        relay->AddData(bytes, range.length);
    }];
}

- (void)URLSession:(NSURLSession *)session
                    task:(NSURLSessionTask *)task
    didCompleteWithError:(NSError *)error
{
    if ( !error )
    {
        // (a redirect that wasn't followed has no response of its own yet)
        if ( !relay->HasResponse() )
        {
            if ( NSURLResponse *response = [task response] )
            {
                winsparkle::http::ResponseInfo info;
                if ( [response isKindOfClass:[NSHTTPURLResponse class]] )
                    info.status = long([(NSHTTPURLResponse*)response statusCode]);
                if ( NSString *url = [[response URL] absoluteString] )
                    info.effectiveUrl = [url UTF8String];
                relay->SetResponse(info);
            }
        }
        relay->Finish();
    }
    else if ( !tlsError.empty() )
    {
        relay->Fail(tlsError);
    }
    else
    {
        relay->Fail([[error localizedDescription] UTF8String]);
    }
}

@end


namespace winsparkle
{
namespace http
{

std::string NativeDescription()
{
    return MacSystemTrustIsCurrent() ? "NSURLSession, system CA certificates"
                                     : "NSURLSession, system and embedded CA certificates";
}


void NativePerform(const Request& req)
{
    auto relay = std::make_shared<TransferRelay>();
    NSURLSession *session = nil;
    NSURLSessionDataTask *task = nil;

    @autoreleasepool
    {
        NSURL *url = [NSURL URLWithString:[NSString stringWithUTF8String:req.url.c_str()]];
        if ( !url )
            throw TransferError(req, "invalid URL.");

        NSURLSessionConfiguration *config = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        [config setURLCache:nil];
        [config setRequestCachePolicy:NSURLRequestReloadIgnoringLocalCacheData];
        // give up on stalled connections, but allow slow downloads
        [config setTimeoutIntervalForRequest:60];

        WXSparkleURLSessionDelegate *delegate = [[WXSparkleURLSessionDelegate alloc] init];
        delegate->relay = relay;
        delegate->httpsOnly = req.IsHttps();
        delegate->trustBundle = !MacSystemTrustIsCurrent();

        NSOperationQueue *queue = [[NSOperationQueue alloc] init];
        [queue setMaxConcurrentOperationCount:1];

        // (the session keeps the delegate until it's invalidated)
        session = [[NSURLSession sessionWithConfiguration:config delegate:delegate delegateQueue:queue] retain];
        [delegate release];
        [queue release];

        NSMutableURLRequest *request = [NSMutableURLRequest requestWithURL:url];
        [request setHTTPMethod:req.headOnly ? @"HEAD" : @"GET"];
        [request setCachePolicy:NSURLRequestReloadIgnoringLocalCacheData];
        [request setValue:[NSString stringWithUTF8String:req.userAgent.c_str()] forHTTPHeaderField:@"User-Agent"];
        for ( const auto& h : req.headers )
        {
            [request setValue:[NSString stringWithUTF8String:h.second.c_str()]
                forHTTPHeaderField:[NSString stringWithUTF8String:h.first.c_str()]];
        }

        task = [[session dataTaskWithRequest:request] retain];
        [task resume];
    }

    std::exception_ptr error;
    try
    {
        relay->Run(req, [task] { [task cancel]; });
    }
    catch ( ... )
    {
        error = std::current_exception();
    }

    if ( error )
        [session invalidateAndCancel];
    else
        [session finishTasksAndInvalidate];
    [task release];
    [session release];

    if ( error )
        std::rethrow_exception(error);
}

} // namespace http
} // namespace winsparkle

#endif // WXSPARKLE_HTTP_NATIVE
