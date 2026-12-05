/*
 * Copyright (C) 2020 Sony Interactive Entertainment Inc.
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
#include "NetworkStorageSession.h"

#if USE(CURL)

#include <WebCore/Cookie.h>
#include <WebCore/CookieJarDB.h>
#include <WebCore/CookieStoreGetOptions.h>
#include <WebCore/CookieUtil.h>
#include <WebCore/CurlContext.h>
#include <WebCore/Site.h>
#include <WebCore/HTTPCookieAcceptPolicy.h>
#include <optional>
#include <wtf/FileSystem.h>
#include <wtf/SharedTask.h>
#include <wtf/URL.h>
#include <wtf/Vector.h>
#include <wtf/WallTime.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringBuilder.h>

namespace WebKit {
using namespace WebCore;

static String defaultCookieJarPath()
{
    static constexpr auto defaultFileName = "cookie.jar.db"_s;
    char* cookieJarPath = getenv("CURL_COOKIE_JAR_PATH");
    if (cookieJarPath)
        return String::fromUTF8(cookieJarPath);

#if PLATFORM(WIN)
    return FileSystem::pathByAppendingComponent(FileSystem::localUserSpecificStorageDirectory(), defaultFileName);
#else
    // FIXME: https://bugs.webkit.org/show_bug.cgi?id=192417
    return defaultFileName;
#endif
}

static String alternativeServicesStorageFile(const String& alternativeServicesDirectory)
{
    static constexpr auto defaultFileName = "altsvc-cache.txt"_s;

    return FileSystem::pathByAppendingComponent(alternativeServicesDirectory, defaultFileName);
}

#if PLATFORM(HAIKU)
// A cookie a document sets with SameSite=Lax or Strict is dropped unless the
// document is same-site with its top-level page (RFC 6265bis 5.7, step 22).
static bool scriptMaySetCookie(const String& cookieString, const SameSiteInfo& sameSiteInfo)
{
    if (sameSiteInfo.isSameSite)
        return true;
    auto cookie = CookieUtil::parseCookieHeader(cookieString);
    return !cookie || cookie->sameSite == Cookie::SameSitePolicy::None;
}

// Tracking prevention (Summit #141): WebKit's third-party cookie policy, as
// Safari applies it. A blocked cross-site request or frame neither sends nor
// stores its site's ordinary cookies; its partitioned (CHIPS) cookies, kept
// for this top-level site only, still work. Storage access grants and the
// host's exceptions lift the block (thirdPartyCookieBlockingDecisionForRequest).
static bool onlyPartitionedCookies(const NetworkStorageSession& session, const URL& firstParty, const URL& url, std::optional<FrameIdentifier> frameID, std::optional<WebPageProxyIdentifier> webPageProxyID, ApplyTrackingPrevention applyTrackingPrevention, ShouldRelaxThirdPartyCookieBlocking shouldRelaxThirdPartyCookieBlocking, IsKnownCrossSiteTracker isKnownCrossSiteTracker)
{
    if (applyTrackingPrevention == ApplyTrackingPrevention::No)
        return false;
    return NetworkStorageSession::shouldBlockCookies(session.thirdPartyCookieBlockingDecisionForRequest(firstParty, url, frameID, webPageProxyID, shouldRelaxThirdPartyCookieBlocking, isKnownCrossSiteTracker));
}
#endif

static std::pair<String, bool> cookiesForSession(const NetworkStorageSession& session, const URL& firstParty, const SameSiteInfo& sameSiteInfo, const URL& url, bool forHTTPHeader, IncludeSecureCookies includeSecureCookies, bool partitionedOnly = false)
{
    StringBuilder cookies;
    bool didAccessSecureCookies = false;
    auto searchHTTPOnly = forHTTPHeader ? std::nullopt : std::optional<bool> { false };
    auto secure = includeSecureCookies == IncludeSecureCookies::Yes ? std::nullopt : std::optional<bool> { false };

    if (auto result = session.cookieDatabase().searchCookies(firstParty, sameSiteInfo, url, searchHTTPOnly, secure, std::nullopt)) {
        for (const auto& cookie : *result) {
#if PLATFORM(HAIKU)
            if (partitionedOnly && cookie.partitionKey.isEmpty())
                continue;
#else
            UNUSED_PARAM(partitionedOnly);
#endif
            if (!cookies.isEmpty())
                cookies.append("; "_s);
            if (!cookie.name.isEmpty())
                cookies.append(cookie.name, '=');
            if (cookie.secure)
                didAccessSecureCookies = true;
            cookies.append(cookie.value);
        }
    }

    return { cookies.toString(), didAccessSecureCookies };
}

NetworkStorageSession::NetworkStorageSession(PAL::SessionID sessionID, const String& alternativeServicesDirectory)
    : WebCore::CookieStorageSession(sessionID)
    // :memory: creates in-memory database, see https://www.sqlite.org/inmemorydb.html
    , m_cookieDatabase(makeUniqueRef<CookieJarDB>(sessionID.isEphemeral() ? ":memory:"_s : defaultCookieJarPath()))
{
    if (!alternativeServicesDirectory.isEmpty()) {
        FileSystem::makeAllDirectories(alternativeServicesDirectory);
        CurlContext::singleton().setAlternativeServicesStorageFile(alternativeServicesStorageFile(alternativeServicesDirectory));
    }
}

NetworkStorageSession::~NetworkStorageSession()
{
    m_cookieDatabase->setCookieChangeHandler(nullptr);
    clearCookiesVersionChangeCallbacks();
}

void NetworkStorageSession::setCookieDatabase(UniqueRef<CookieJarDB>&& cookieDatabase)
{
    m_cookieDatabase->setCookieChangeHandler(nullptr);
    m_cookieDatabase = WTF::move(cookieDatabase);
    if (m_cookieDatabaseChangeHandler)
        this->cookieDatabase().setCookieChangeHandler(m_cookieDatabaseChangeHandler.copyRef());
}

void NetworkStorageSession::setCookieChangeHandler(RefPtr<CookieJarDB::ChangeHandler>&& handler)
{
    m_cookieChangeHandler = WTF::move(handler);
    updateCookieDatabaseChangeHandler();
}

void NetworkStorageSession::updateCookieDatabaseChangeHandler()
{
    // The jar keeps an expiry timer while it has a handler: install one only
    // while someone listens.
#if HAVE(COOKIE_CHANGE_LISTENER_API)
    bool wanted = m_cookieChangeHandler || !m_cookieChangeObservers.isEmpty();
#else
    bool wanted = !!m_cookieChangeHandler;
#endif
    if (wanted == !!m_cookieDatabaseChangeHandler)
        return;
    if (wanted) {
        m_cookieDatabaseChangeHandler = createSharedTask<void(Vector<CookieChange>&&)>([this](Vector<CookieChange>&& changes) {
            cookieDatabaseDidChange(WTF::move(changes));
        });
    } else
        m_cookieDatabaseChangeHandler = nullptr;
    cookieDatabase().setCookieChangeHandler(m_cookieDatabaseChangeHandler.copyRef());
}

#if HAVE(COOKIE_CHANGE_LISTENER_API)
static bool isSameCookieRow(const Cookie& a, const Cookie& b)
{
    return a.name == b.name && a.domain == b.domain && a.path == b.path && a.partitionKey == b.partitionKey;
}

#endif

void NetworkStorageSession::cookieDatabaseDidChange(Vector<CookieChange>&& changes)
{
#if HAVE(COOKIE_CHANGE_LISTENER_API)
    // cookieStore change listeners (Summit #147), by host, as the soup port
    // reports them: a cookie that replaces another is one change, not a
    // deletion and an addition; HttpOnly cookies are never reported. A
    // partitioned cookie goes only to the host whose own site partitions it.
    if (!m_cookieChangeObservers.isEmpty()) {
        for (auto& host : copyToVector(m_cookieChangeObservers.keys())) {
            Vector<Cookie> added;
            Vector<Cookie> deleted;
            String hostSite;
            for (auto& change : changes) {
                auto& cookie = change.cookie;
                if (cookie.httpOnly || !CookieUtil::domainMatch(cookie.domain.convertToASCIILowercase(), host))
                    continue;
                if (!cookie.partitionKey.isEmpty()) {
                    if (hostSite.isNull())
                        hostSite = Site { URL { makeString("https://"_s, host, '/') } }.toString();
                    if (cookie.partitionKey != hostSite)
                        continue;
                }
                if (!change.removed) {
                    added.append(cookie);
                    continue;
                }
                bool replaced = changes.containsIf([&](auto& other) {
                    return !other.removed && isSameCookieRow(other.cookie, cookie);
                });
                if (!replaced)
                    deleted.append(cookie);
            }
            if (added.isEmpty() && deleted.isEmpty())
                continue;
            auto observers = m_cookieChangeObservers.getOptional(host);
            if (!observers)
                continue;
            for (auto& observer : *observers) {
                if (!deleted.isEmpty())
                    observer.cookiesDeleted(host, deleted);
                if (!added.isEmpty())
                    observer.cookiesAdded(host, added);
            }
        }
    }
#endif

    if (RefPtr handler = m_cookieChangeHandler)
        handler->run(WTF::move(changes));
}

#if HAVE(COOKIE_CHANGE_LISTENER_API)
bool NetworkStorageSession::startListeningForCookieChangeNotifications(CookieChangeObserver& observer, const URL& url, const URL& firstParty, FrameIdentifier frameID, WebPageProxyIdentifier webPageProxyID, ShouldRelaxThirdPartyCookieBlocking shouldRelaxThirdPartyCookieBlocking, IsKnownCrossSiteTracker isKnownCrossSiteTracker)
{
    if (shouldBlockCookies(firstParty, url, frameID, webPageProxyID, shouldRelaxThirdPartyCookieBlocking, isKnownCrossSiteTracker))
        return false;

    auto host = url.host().convertToASCIILowercase();
    if (host.isEmpty())
        return false;
    m_cookieChangeObservers.ensure(host, [] {
        return WeakHashSet<CookieChangeObserver> { };
    }).iterator->value.add(observer);
    updateCookieDatabaseChangeHandler();
    return true;
}

void NetworkStorageSession::stopListeningForCookieChangeNotifications(CookieChangeObserver& observer, const HashSet<String>& hosts)
{
    for (auto& host : hosts) {
        auto it = m_cookieChangeObservers.find(host.convertToASCIILowercase());
        if (it == m_cookieChangeObservers.end())
            continue;
        it->value.remove(observer);
        if (it->value.isEmptyIgnoringNullReferences())
            m_cookieChangeObservers.remove(it);
    }
    updateCookieDatabaseChangeHandler();
}
#endif

CookieJarDB& NetworkStorageSession::cookieDatabase() const
{
    m_cookieDatabase->open();
    return m_cookieDatabase;
}

void NetworkStorageSession::setCookiesFromDOM(const URL& firstParty, const SameSiteInfo& sameSiteInfo, const URL& url, [[maybe_unused]] std::optional<FrameIdentifier> frameID, std::optional<WebPageProxyIdentifier> webPageProxyID, [[maybe_unused]] ApplyTrackingPrevention applyTrackingPrevention, RequiresScriptTrackingPrivacy requiresScriptTrackingPrivacy, const String& value, [[maybe_unused]] ShouldRelaxThirdPartyCookieBlocking shouldRelaxThirdPartyCookieBlocking, [[maybe_unused]] IsKnownCrossSiteTracker isKnownCrossSiteTracker) const
{
#if PLATFORM(HAIKU)
    if (!scriptMaySetCookie(value, sameSiteInfo))
        return;
    if (onlyPartitionedCookies(*this, firstParty, url, frameID, webPageProxyID, applyTrackingPrevention, shouldRelaxThirdPartyCookieBlocking, isKnownCrossSiteTracker)) {
        bool partitioned = false;
        if (!CookieUtil::parseCookieHeader(value, &partitioned) || !partitioned)
            return;
    }
#else
    UNUSED_PARAM(sameSiteInfo);
#endif
    auto cappedLifetime = clientSideCookieCap(RegistrableDomain { firstParty }, requiresScriptTrackingPrivacy, webPageProxyID);
    cookieDatabase().setCookie(firstParty, url, value, CookieJarDB::Source::Script, cappedLifetime);
}

// The Cookie Store API (cookieStore.set and delete, Summit #147): the same
// rules as document.cookie. WebCore has checked the name, domain and path
// against the document's URL.
bool NetworkStorageSession::setCookieFromDOM(const URL& firstParty, const SameSiteInfo& sameSiteInfo, const URL& url, [[maybe_unused]] std::optional<FrameIdentifier> frameID, std::optional<WebPageProxyIdentifier> webPageProxyID, [[maybe_unused]] ApplyTrackingPrevention applyTrackingPrevention, RequiresScriptTrackingPrivacy requiresScriptTrackingPrivacy, const Cookie& cookie, [[maybe_unused]] ShouldRelaxThirdPartyCookieBlocking shouldRelaxThirdPartyCookieBlocking, [[maybe_unused]] IsKnownCrossSiteTracker isKnownCrossSiteTracker) const
{
#if PLATFORM(HAIKU)
    if (cookie.httpOnly)
        return false;
    if (!sameSiteInfo.isSameSite && cookie.sameSite != Cookie::SameSitePolicy::None)
        return false;
    if (cookie.partitionKey.isEmpty() && onlyPartitionedCookies(*this, firstParty, url, frameID, webPageProxyID, applyTrackingPrevention, shouldRelaxThirdPartyCookieBlocking, isKnownCrossSiteTracker))
        return false;
    // A script may not replace an HttpOnly cookie of the same name and path.
    if (auto existing = cookieDatabase().searchCookies(firstParty, SameSiteInfo { .isSameSite = true, .isTopSite = true, .isSafeHTTPMethod = true }, url, std::optional<bool> { true }, std::nullopt, std::nullopt)) {
        for (const auto& other : *existing) {
            if (other.name == cookie.name && other.path == cookie.path)
                return false;
        }
    }
    Cookie stored = cookie;
    // Safari's cap on the lifetime of cookies that scripts set.
    if (auto cappedLifetime = clientSideCookieCap(RegistrableDomain { firstParty }, requiresScriptTrackingPrivacy, webPageProxyID)) {
        double cap = (WallTime::now() + *cappedLifetime).secondsSinceEpoch().milliseconds();
        if (!stored.expires || *stored.expires > cap) {
            stored.expires = cap;
            stored.session = false;
        }
    }
    if (stored.created <= 0)
        stored.created = WallTime::now().secondsSinceEpoch().milliseconds();
    return cookieDatabase().setCookie(stored);
#else
    UNUSED_PARAM(firstParty);
    UNUSED_PARAM(sameSiteInfo);
    UNUSED_PARAM(url);
    UNUSED_PARAM(webPageProxyID);
    UNUSED_PARAM(requiresScriptTrackingPrivacy);
    UNUSED_PARAM(cookie);
    return false;
#endif
}

void NetworkStorageSession::setCookiesFromHTTPResponse(const URL& firstParty, const URL& url, const String& value) const
{
    cookieDatabase().setCookie(firstParty, url, value, CookieJarDB::Source::Network);
}

void NetworkStorageSession::setCookieAcceptPolicy(CookieAcceptPolicy policy) const
{
    cookieDatabase().setAcceptPolicy(policy);
}

HTTPCookieAcceptPolicy NetworkStorageSession::cookieAcceptPolicy() const
{
    switch (cookieDatabase().acceptPolicy()) {
    case CookieAcceptPolicy::Always:
        return HTTPCookieAcceptPolicy::AlwaysAccept;
    case CookieAcceptPolicy::Never:
        return HTTPCookieAcceptPolicy::Never;
    case CookieAcceptPolicy::OnlyFromMainDocumentDomain:
        return HTTPCookieAcceptPolicy::OnlyFromMainDocumentDomain;
    case CookieAcceptPolicy::ExclusivelyFromMainDocumentDomain:
        return HTTPCookieAcceptPolicy::ExclusivelyFromMainDocumentDomain;
    }

    ASSERT_NOT_REACHED();
    return HTTPCookieAcceptPolicy::OnlyFromMainDocumentDomain;
}

std::pair<String, bool> NetworkStorageSession::cookiesForDOM(const URL& firstParty, const SameSiteInfo& sameSiteInfo, const URL& url, [[maybe_unused]] std::optional<FrameIdentifier> frameID, [[maybe_unused]] std::optional<WebPageProxyIdentifier> webPageProxyID, IncludeSecureCookies includeSecureCookies, [[maybe_unused]] ApplyTrackingPrevention applyTrackingPrevention, [[maybe_unused]] ShouldRelaxThirdPartyCookieBlocking shouldRelaxThirdPartyCookieBlocking, [[maybe_unused]] IsKnownCrossSiteTracker isKnownCrossSiteTracker) const
{
#if PLATFORM(HAIKU)
    bool partitionedOnly = onlyPartitionedCookies(*this, firstParty, url, frameID, webPageProxyID, applyTrackingPrevention, shouldRelaxThirdPartyCookieBlocking, isKnownCrossSiteTracker);
    return cookiesForSession(*this, firstParty, sameSiteInfo, url, false, includeSecureCookies, partitionedOnly);
#else
    return cookiesForSession(*this, firstParty, sameSiteInfo, url, false, includeSecureCookies);
#endif
}

// cookieStore.get and getAll (Summit #147): what document.cookie would give,
// as Cookie records.
std::optional<Vector<Cookie>> NetworkStorageSession::cookiesForDOMAsVector(const URL& firstParty, const SameSiteInfo& sameSiteInfo, const URL& url, [[maybe_unused]] std::optional<FrameIdentifier> frameID, [[maybe_unused]] std::optional<WebPageProxyIdentifier> webPageProxyID, IncludeSecureCookies includeSecureCookies, [[maybe_unused]] ApplyTrackingPrevention applyTrackingPrevention, [[maybe_unused]] ShouldRelaxThirdPartyCookieBlocking shouldRelaxThirdPartyCookieBlocking, [[maybe_unused]] IsKnownCrossSiteTracker isKnownCrossSiteTracker, CookieStoreGetOptions&& options) const
{
#if PLATFORM(HAIKU)
    bool partitionedOnly = onlyPartitionedCookies(*this, firstParty, url, frameID, webPageProxyID, applyTrackingPrevention, shouldRelaxThirdPartyCookieBlocking, isKnownCrossSiteTracker);
    auto secure = includeSecureCookies == IncludeSecureCookies::Yes ? std::nullopt : std::optional<bool> { false };
    auto found = cookieDatabase().searchCookies(firstParty, sameSiteInfo, url, std::optional<bool> { false }, secure, std::nullopt);
    Vector<Cookie> cookies;
    if (!found)
        return cookies;
    for (auto& cookie : *found) {
        if (partitionedOnly && cookie.partitionKey.isEmpty())
            continue;
        if (!options.name.isNull() && options.name != cookie.name)
            continue;
        cookies.append(WTF::move(cookie));
    }
    return cookies;
#else
    UNUSED_PARAM(firstParty);
    UNUSED_PARAM(sameSiteInfo);
    UNUSED_PARAM(url);
    UNUSED_PARAM(includeSecureCookies);
    UNUSED_PARAM(options);
    return std::nullopt;
#endif
}

void NetworkStorageSession::setCookies(const Vector<Cookie>& cookies, const URL&, const URL& /* mainDocumentURL */)
{
    for (const auto& cookie : cookies)
        cookieDatabase().setCookie(cookie);
}

void NetworkStorageSession::setCookie(const Cookie& cookie)
{
    cookieDatabase().setCookie(cookie);
}

void NetworkStorageSession::setCookie(const Cookie& cookie, const URL&, const URL&)
{
    setCookie(cookie);
}

void NetworkStorageSession::deleteCookie(const Cookie& cookie, CompletionHandler<void()>&& completionHandler)
{
    cookieDatabase().deleteCookie(cookie);
    completionHandler();
}

void NetworkStorageSession::deleteCookie(const URL&, const URL& url, const String& name, CompletionHandler<void()>&& completionHandler) const
{
    cookieDatabase().deleteCookie(url.string(), name);
    completionHandler();
}

void NetworkStorageSession::deleteAllCookies(CompletionHandler<void()>&& completionHandler)
{
    cookieDatabase().deleteAllCookies();
    completionHandler();
}

void NetworkStorageSession::deleteAllCookiesModifiedSince(WallTime since, CompletionHandler<void()>&& completionHandler)
{
    cookieDatabase().deleteCookiesModifiedSince(since);
    completionHandler();
}

void NetworkStorageSession::deleteCookiesForHostnames(std::span<const String> cookieHostNames, IncludeHttpOnlyCookies includeHttpOnlyCookies, ScriptWrittenCookiesOnly, ExemptAllowlistedCookies, CompletionHandler<void()>&& completionHandler)
{
    for (auto hostname : cookieHostNames)
        cookieDatabase().deleteCookiesForHostname(hostname, includeHttpOnlyCookies);
    completionHandler();
}

Vector<Cookie> NetworkStorageSession::domCookiesForHost(const URL& url)
{
    return cookieDatabase().domCookiesForHost(url);
}

Vector<Cookie> NetworkStorageSession::getAllCookies()
{
    return cookieDatabase().getAllCookies();
}

void NetworkStorageSession::getHostnamesWithCookies(HashSet<String>& hostnames)
{
    hostnames = cookieDatabase().allDomains();
}

Vector<Cookie> NetworkStorageSession::getCookies(const URL& url)
{
    if (!url.isValid() || !url.protocolIsInHTTPFamily())
        return { };
    std::optional<bool> secureFilter = url.protocolIs("https"_s) ? std::nullopt : std::optional<bool> { false };
    auto cookies = cookieDatabase().searchCookies(url, SameSiteInfo { .isSameSite = true, .isTopSite = true, .isSafeHTTPMethod = true }, url, std::nullopt, secureFilter, std::nullopt);
    return cookies ? WTF::move(*cookies) : Vector<Cookie> { };
}

void NetworkStorageSession::hasCookies([[maybe_unused]] const RegistrableDomain& domain, CompletionHandler<void(bool)>&& completionHandler) const
{
#if PLATFORM(HAIKU)
    // document.hasStorageAccess() of a frame whose cookies are not blocked
    // (a site the user made an exception for, Summit #141) is whether its
    // site has any.
    for (auto& host : cookieDatabase().allDomains()) {
        if (domain.matches(URL { makeString("https://"_s, host.startsWith('.') ? host.substring(1) : host, '/') })) {
            completionHandler(true);
            return;
        }
    }
#else
    // FIXME: Implement.
#endif
    completionHandler(false);
}

bool NetworkStorageSession::getRawCookies(const URL& firstParty, const SameSiteInfo& sameSiteInfo, const URL& url, [[maybe_unused]] std::optional<FrameIdentifier> frameID, [[maybe_unused]] std::optional<WebPageProxyIdentifier> webPageProxyID, [[maybe_unused]] ApplyTrackingPrevention applyTrackingPrevention, [[maybe_unused]] ShouldRelaxThirdPartyCookieBlocking shouldRelaxThirdPartyCookieBlocking, Vector<Cookie>& rawCookies) const
{
    auto cookies = cookieDatabase().searchCookies(firstParty, sameSiteInfo, url, std::nullopt, std::nullopt, std::nullopt);
    if (!cookies)
        return false;

#if PLATFORM(HAIKU)
    bool partitionedOnly = onlyPartitionedCookies(*this, firstParty, url, frameID, webPageProxyID, applyTrackingPrevention, shouldRelaxThirdPartyCookieBlocking, IsKnownCrossSiteTracker::No);
    if (partitionedOnly) {
        cookies->removeAllMatching([](auto& cookie) {
            return cookie.partitionKey.isEmpty();
        });
    }
#endif
    rawCookies = WTF::move(*cookies);
    return true;
}

std::pair<String, bool> NetworkStorageSession::cookieRequestHeaderFieldValue(const URL& firstParty, const SameSiteInfo& sameSiteInfo, const URL& url, [[maybe_unused]] std::optional<FrameIdentifier> frameID, [[maybe_unused]] std::optional<WebPageProxyIdentifier> webPageProxyID, IncludeSecureCookies includeSecureCookies, [[maybe_unused]] ApplyTrackingPrevention applyTrackingPrevention, [[maybe_unused]] ShouldRelaxThirdPartyCookieBlocking shouldRelaxThirdPartyCookieBlocking, [[maybe_unused]] IsKnownCrossSiteTracker isKnownCrossSiteTracker) const
{
#if PLATFORM(HAIKU)
    bool partitionedOnly = onlyPartitionedCookies(*this, firstParty, url, frameID, webPageProxyID, applyTrackingPrevention, shouldRelaxThirdPartyCookieBlocking, isKnownCrossSiteTracker);
    return cookiesForSession(*this, firstParty, sameSiteInfo, url, true, includeSecureCookies, partitionedOnly);
#else
    return cookiesForSession(*this, firstParty, sameSiteInfo, url, true, includeSecureCookies);
#endif
}

void NetworkStorageSession::setProxySettings(const CurlProxySettings& proxySettings)
{
    CurlContext::singleton().setProxySettings(proxySettings);
}

void NetworkStorageSession::clearAlternativeServices()
{
    CurlContext::singleton().clearAlternativeServicesStorageFile();
}

} // namespace WebKit

#endif // USE(CURL)
