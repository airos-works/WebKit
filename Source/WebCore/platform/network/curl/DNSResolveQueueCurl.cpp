/*
 * Copyright (C) 2008 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE AND ITS CONTRIBUTORS "AS IS" AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE. 
 */

#include "config.h"
#include "DNSResolveQueueCurl.h"

#if USE(CURL)

#include "NotImplemented.h"
#include <wtf/TZoneMallocInlines.h>

#if PLATFORM(HAIKU)
#include "CurlContext.h"
#if USE(SUMMIT)
#include "CurlNetworkSettingsHaiku.h"
#endif
#include <cstdlib>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <wtf/HashMap.h>
#include <wtf/MainThread.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/Threading.h>
#include <wtf/text/CString.h>
#include <wtf/text/MakeString.h>
#endif

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(DNSResolveQueueCurl);

#if PLATFORM(HAIKU)
void DNSResolveQueueCurl::updateIsUsingProxy()
{
    // Through a proxy, the names a page uses are the proxy's to resolve.
    auto mode = CurlContext::singleton().proxySettings().mode();
    bool fromEnvironment = mode == CurlProxySettings::Mode::Default
        && (getenv("all_proxy") || getenv("ALL_PROXY") || getenv("https_proxy") || getenv("HTTPS_PROXY") || getenv("http_proxy"));
    m_isUsingProxy = mode == CurlProxySettings::Mode::Custom || fromEnvironment;
#if USE(SUMMIT)
    // The profile's proxy (#329): one that resolves names gets them all.
    if (auto settings = CurlNetworkSettingsHaiku::processDefaultHaiku()) {
        URL probe { "https://example.com/"_s };
        if (settings->usesProxy(probe))
            m_isUsingProxy = settings->proxyResolvesNames(probe);
    }
#endif
}

static curl_socket_t refuseSocketHaiku(void*, curlsocktype, struct curl_sockaddr*)
{
    return CURL_SOCKET_BAD;
}

// <link rel=dns-prefetch> and the like: the name is resolved into libcurl's
// DNS cache, which every transfer of the network process shares, so the
// first request to the server does not wait for DNS (30-50 ms here, a round
// trip to the resolver; Haiku keeps no cache of its own). Nothing connects:
// the socket libcurl asks for is refused once the address is known.
void DNSResolveQueueCurl::platformResolve(const String& hostname)
{
#if USE(SUMMIT)
    // Never an .onion name (RFC 7686, #331).
    if (CurlNetworkSettingsHaiku::isOnionHost(hostname)) {
        DNSResolveQueue::singleton().decrementRequestCount();
        return;
    }
#endif
    auto& context = CurlContext::singleton();
    auto url = makeUTF8CString(makeString("https://"_s, hostname, '/'));
#if USE(SUMMIT)
    // Looked up as the profile's requests will be (#338): over DNS over HTTPS
    // when they are, never by the system's resolver behind their back.
    RefPtr settings = CurlNetworkSettingsHaiku::processDefaultHaiku();
#endif
    Thread::create("DNS prefetch"_s, [url = WTF::move(url), share = context.shareHandle().handle(), timeout = context.dnsCacheTimeout()
#if USE(SUMMIT)
        , settings = WTF::move(settings)
#endif
    ] {
        if (CURL* handle = curl_easy_init()) {
            curl_easy_setopt(handle, CURLOPT_URL, url.data());
#if USE(SUMMIT)
            curl_slist* headers = nullptr;
            curl_slist* resolve = settings ? settings->applyToPlainHandle(handle, URL { String::fromUTF8(url.span()) }, headers) : nullptr;
#endif
            curl_easy_setopt(handle, CURLOPT_SHARE, share);
            curl_easy_setopt(handle, CURLOPT_DNS_CACHE_TIMEOUT, static_cast<long>(timeout.seconds()));
            curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
            curl_easy_setopt(handle, CURLOPT_CONNECT_ONLY, 1L);
            curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 10L);
            curl_easy_setopt(handle, CURLOPT_OPENSOCKETFUNCTION, refuseSocketHaiku);
            curl_easy_perform(handle);
            curl_easy_cleanup(handle);
#if USE(SUMMIT)
            curl_slist_free_all(headers);
            curl_slist_free_all(resolve);
#endif
        }
        callOnMainThread([] {
            DNSResolveQueue::singleton().decrementRequestCount();
        });
    }, ThreadType::Network)->detach();
}
#else
void DNSResolveQueueCurl::updateIsUsingProxy()
{
    notImplemented();
}

void DNSResolveQueueCurl::platformResolve(const String& /* hostname */)
{
    notImplemented();
}
#endif

#if PLATFORM(HAIKU)
// WebRTC resolves the names in ICE candidates and STUN/TURN server URLs here
// (NetworkRTCProvider::createResolver): the <uuid>.local names of a peer in
// another web process or on another machine, which air/OS's getaddrinfo()
// asks the network for with multicast DNS (up to three seconds), and server
// names. getaddrinfo() blocks, so each name gets a thread of its own; the
// answer is handed over on the main thread unless stopResolve() came first.
static HashMap<uint64_t, DNSCompletionHandler>& pendingResolves()
{
    static NeverDestroyed<HashMap<uint64_t, DNSCompletionHandler>> resolves;
    return resolves.get();
}

void DNSResolveQueueCurl::resolve(const String& hostname, uint64_t identifier, DNSCompletionHandler&& completionHandler)
{
    ASSERT(isMainThread());
    if (auto previous = pendingResolves().take(identifier))
        previous(makeUnexpected(DNSError::Cancelled));
    pendingResolves().set(identifier, WTF::move(completionHandler));

    Thread::create("DNS resolve"_s, [hostname = makeUTF8CString(hostname), identifier] {
        Vector<IPAddress> addresses;
        struct addrinfo hints { };
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_DGRAM;
        struct addrinfo* result = nullptr;
        if (!getaddrinfo(hostname.legacyCStringPointer(), nullptr, &hints, &result)) {
            for (auto* info = result; info; info = info->ai_next) {
                if (info->ai_family == AF_INET)
                    addresses.append(IPAddress { reinterpret_cast<struct sockaddr_in*>(info->ai_addr)->sin_addr });
                else if (info->ai_family == AF_INET6)
                    addresses.append(IPAddress { reinterpret_cast<struct sockaddr_in6*>(info->ai_addr)->sin6_addr });
            }
            freeaddrinfo(result);
        }
        callOnMainThread([identifier, addresses = WTF::move(addresses)]() mutable {
            auto completionHandler = pendingResolves().take(identifier);
            if (!completionHandler)
                return;
            if (addresses.isEmpty())
                completionHandler(makeUnexpected(DNSError::CannotResolve));
            else
                completionHandler(WTF::move(addresses));
        });
    }, ThreadType::Network)->detach();
}

void DNSResolveQueueCurl::stopResolve(uint64_t identifier)
{
    ASSERT(isMainThread());
    if (auto completionHandler = pendingResolves().take(identifier))
        completionHandler(makeUnexpected(DNSError::Cancelled));
}
#else
void DNSResolveQueueCurl::resolve(const String& /* hostname */, uint64_t /* identifier */, DNSCompletionHandler&& /* completionHandler */)
{
    notImplemented();
}

void DNSResolveQueueCurl::stopResolve(uint64_t /* identifier */)
{
    notImplemented();
}
#endif

}

#endif
