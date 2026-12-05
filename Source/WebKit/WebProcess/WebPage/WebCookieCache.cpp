/*
 * Copyright (C) 2020-2025 Apple Inc. All rights reserved.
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
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "WebCookieCache.h"

#include "NetworkConnectionToWebProcessMessages.h"
#include "NetworkProcessConnection.h"
#include "WebCookieJar.h"
#include "WebProcess.h"
#include <WebCore/Cookie.h>
#if USE(CURL)
#include "NetworkStorageSession.h"
#include <WebCore/CookieJarDB.h>
#include <WebCore/HTTPCookieAcceptPolicy.h>
#endif
#include <wtf/Borrow.h>
#include <wtf/text/StringBuilder.h>

namespace WebKit {

using namespace WebCore;

WebCookieCache::~WebCookieCache() = default;

bool WebCookieCache::isSupported()
{
#if HAVE(COOKIE_CHANGE_LISTENER_API) && USE(CURL)
    // First-party document.cookie reads are answered here instead of with a
    // synchronous message to the network process and an SQL query there
    // (#207). SUMMIT_COOKIE_CACHE=0 sends every read to the network process.
    static const bool enabled = [] {
        const char* value = getenv("SUMMIT_COOKIE_CACHE");
        return !value || strcmp(value, "0");
    }();
    return enabled;
#elif HAVE(COOKIE_CHANGE_LISTENER_API)
    return true;
#else
    return false;
#endif
}

static String cookiesToString(const Vector<WebCore::Cookie>& cookies)
{
    StringBuilder cookiesBuilder;
    for (auto& cookie : borrow(cookies)) {
        if (cookie.name.isEmpty())
            continue;
        ASSERT(!cookie.httpOnly);
        if (cookie.httpOnly)
            continue;
        if (!cookiesBuilder.isEmpty())
            cookiesBuilder.append("; "_s);
        cookiesBuilder.append(WebCore::CookieUtil::cookieStringForScript(cookie.name));
        cookiesBuilder.append('=');
        cookiesBuilder.append(WebCore::CookieUtil::cookieStringForScript(cookie.value));
    }
    return cookiesBuilder.toString();
}

String WebCookieCache::cookiesForDOM(const URL& firstParty, const SameSiteInfo& sameSiteInfo, const URL& url, FrameIdentifier frameID, WebPageProxyIdentifier webPageProxyID, IncludeSecureCookies includeSecureCookies)
{
    bool hasCacheForHost = m_hostsWithInMemoryStorage.contains<StringViewHashTranslator>(url.host());
    if (!hasCacheForHost || cacheMayBeOutOfSync()) {
        auto host = url.host().toString();
#if HAVE(COOKIE_CHANGE_LISTENER_API)
        if (!hasCacheForHost)
            protect(WebProcess::singleton().cookieJar())->addChangeListenerWithAccess(url, firstParty, frameID, webPageProxyID, *this);
#endif
        auto sendResult = protect(WebProcess::singleton().ensureNetworkProcessConnection().connection())->sendSync(Messages::NetworkConnectionToWebProcess::DomCookiesForHost(url), 0);
        if (!sendResult.succeeded())
            return { };

        auto& [optionalCookies] = sendResult.reply();
        if (!optionalCookies)
            return { };
        auto& cookies = *optionalCookies;

        if (hasCacheForHost)
            return cookiesToString(cookies);

        pruneCacheIfNecessary();
        m_hostsWithInMemoryStorage.add(WTF::move(host));

        CheckedRef inMemoryStorageSession = this->inMemoryStorageSession();
        for (auto& cookie : borrow(cookies))
            inMemoryStorageSession->setCookie(cookie);
    }
    return protect(inMemoryStorageSession())->cookiesForDOM(firstParty, sameSiteInfo, url, frameID, webPageProxyID, includeSecureCookies, ApplyTrackingPrevention::No, ShouldRelaxThirdPartyCookieBlocking::No, IsKnownCrossSiteTracker::No).first;
}

void WebCookieCache::setCookiesFromDOM(const URL& firstParty, const SameSiteInfo& sameSiteInfo, const URL& url, FrameIdentifier frameID, WebPageProxyIdentifier webPageProxyID, const String& cookieString, ShouldRelaxThirdPartyCookieBlocking shouldRelaxThirdPartyCookieBlocking)
{
    if (m_hostsWithInMemoryStorage.contains<StringViewHashTranslator>(url.host()))
        protect(inMemoryStorageSession())->setCookiesFromDOM(firstParty, sameSiteInfo, url, frameID, webPageProxyID, ApplyTrackingPrevention::No, RequiresScriptTrackingPrivacy::No, cookieString, shouldRelaxThirdPartyCookieBlocking, IsKnownCrossSiteTracker::No);
}

PendingCookieUpdateCounter::Token WebCookieCache::willSetCookieFromDOM()
{
    return m_pendingCookieUpdateCounter.count();
}

void WebCookieCache::didSetCookieFromDOM(PendingCookieUpdateCounter::Token, const URL& firstParty, const SameSiteInfo& sameSiteInfo, const URL& url, FrameIdentifier frameID, WebPageProxyIdentifier webPageProxyID, const WebCore::Cookie& cookie, ShouldRelaxThirdPartyCookieBlocking shouldRelaxThirdPartyCookieBlocking)
{
    if (m_hostsWithInMemoryStorage.contains<StringViewHashTranslator>(url.host()))
        protect(inMemoryStorageSession())->setCookieFromDOM(firstParty, sameSiteInfo, url, frameID, webPageProxyID, ApplyTrackingPrevention::No, RequiresScriptTrackingPrivacy::No, cookie, shouldRelaxThirdPartyCookieBlocking, IsKnownCrossSiteTracker::No);
}

void WebCookieCache::cookiesAdded(const String& host, const Vector<WebCore::Cookie>& cookies)
{
    if (!m_hostsWithInMemoryStorage.contains(host))
        return;

    CheckedRef inMemoryStorageSession = this->inMemoryStorageSession();
    for (auto& cookie : borrow(cookies))
        inMemoryStorageSession->setCookie(cookie);
}

void WebCookieCache::cookiesDeleted(const String& host, const Vector<WebCore::Cookie>& cookies)
{
    if (!m_hostsWithInMemoryStorage.contains(host))
        return;

    CheckedRef inMemoryStorageSession = this->inMemoryStorageSession();
    for (auto& cookie : borrow(cookies))
        inMemoryStorageSession->deleteCookie(cookie, [] { });
}

void WebCookieCache::allCookiesDeleted()
{
    clear();
}

void WebCookieCache::clear()
{
#if HAVE(COOKIE_CHANGE_LISTENER_API)
    for (auto& host : m_hostsWithInMemoryStorage)
        protect(WebProcess::singleton().cookieJar())->removeChangeListener(host, *this);
#endif
    m_hostsWithInMemoryStorage.clear();
    m_inMemoryStorageSession = nullptr;
}

void WebCookieCache::clearForHost(const String& host)
{
    String removedHost = m_hostsWithInMemoryStorage.take(host);
    if (removedHost.isNull())
        return;

    protect(inMemoryStorageSession())->deleteCookiesForHostnames(singleElementSpan(removedHost), [] { });
#if HAVE(COOKIE_CHANGE_LISTENER_API)
    protect(WebProcess::singleton().cookieJar())->removeChangeListener(removedHost, *this);
#endif
}

void WebCookieCache::pruneCacheIfNecessary()
{
    // We may want to raise this limit if we start using the cache for third-party iframes.
    static const unsigned maxCachedHosts = 5;

    while (m_hostsWithInMemoryStorage.size() >= maxCachedHosts)
        clearForHost(*m_hostsWithInMemoryStorage.random());
}

#if USE(CURL)
NetworkStorageSession& WebCookieCache::inMemoryStorageSession() LIFETIME_BOUND
{
    if (!m_inMemoryStorageSession) {
        // No Alt-Svc directory: this session never makes requests. The jar it
        // starts with names the profile's cookie file but is replaced before
        // anything opens it.
        m_inMemoryStorageSession = makeUnique<NetworkStorageSession>(WebProcess::singleton().sessionID());
        m_inMemoryStorageSession->setCookieDatabase(makeUniqueRef<CookieJarDB>(":memory:"_s));

        auto policy = CookieAcceptPolicy::OnlyFromMainDocumentDomain;
        switch (WebProcess::singleton().ensureNetworkProcessConnection().cookieAcceptPolicy()) {
        case HTTPCookieAcceptPolicy::AlwaysAccept:
            policy = CookieAcceptPolicy::Always;
            break;
        case HTTPCookieAcceptPolicy::Never:
            policy = CookieAcceptPolicy::Never;
            break;
        case HTTPCookieAcceptPolicy::OnlyFromMainDocumentDomain:
            policy = CookieAcceptPolicy::OnlyFromMainDocumentDomain;
            break;
        case HTTPCookieAcceptPolicy::ExclusivelyFromMainDocumentDomain:
            policy = CookieAcceptPolicy::ExclusivelyFromMainDocumentDomain;
            break;
        }
        m_inMemoryStorageSession->setCookieAcceptPolicy(policy);
    }
    return *m_inMemoryStorageSession;
}

void WebCookieCache::setOptInCookiePartitioningEnabled(bool)
{
}
#elif !PLATFORM(COCOA) && !USE(SOUP)
NetworkStorageSession& WebCookieCache::inMemoryStorageSession() LIFETIME_BOUND
{
    ASSERT_NOT_IMPLEMENTED_YET();
    return *m_inMemoryStorageSession;
}

void WebCookieCache::setOptInCookiePartitioningEnabled(bool)
{
#if ENABLE(OPT_IN_PARTITIONED_COOKIES)
    ASSERT_NOT_IMPLEMENTED_YET();
#endif
}
#endif

bool WebCookieCache::cacheMayBeOutOfSync() const
{
    return m_pendingCookieUpdateCounter.value() > 0;
}

} // namespace WebKit
