/*
 * Copyright (C) 2016 Igalia S.L.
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
#include "NetworkSessionSoup.h"

#if OS(ANDROID)
#endif

#include "NetworkProcess.h"
#include "NetworkSessionCreationParameters.h"
#include "NetworkStorageSession.h"
#include "WebCookieManager.h"
#include "WebSocketTaskSoup.h"
#include <WebCore/DeprecatedGlobalSettings.h>
#include <WebCore/RegistrableDomain.h>
#include <WebCore/ResourceRequest.h>
#include <WebCore/SoupNetworkSession.h>
#include <libsoup/soup.h>
#include <wtf/TZoneMallocInlines.h>
#if USE(SUMMIT)
#include "Logging.h"
#include <WebCore/RegistrableDomain.h>
#include <WebCore/ResourceError.h>
#include <wtf/JSONValues.h>
#include <wtf/glib/GUniquePtr.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringBuilder.h>
#include <wtf/text/StringToIntegerConversion.h>
#endif

namespace WebKit {
using namespace WebCore;

WTF_MAKE_TZONE_ALLOCATED_IMPL(NetworkSessionSoup);

NetworkSessionSoup::NetworkSessionSoup(const NetworkSessionCreationParameters& parameters)
    : NetworkSession(parameters)
    , m_networkSession(makeUnique<SoupNetworkSession>(m_sessionID))
    , m_persistentCredentialStorageEnabled(parameters.persistentCredentialStorageEnabled)
{
    CheckedPtr storageSession = networkStorageSession();
    ASSERT(storageSession);

    storageSession->setCookieAcceptPolicy(parameters.cookieAcceptPolicy);

    setIgnoreTLSErrors(parameters.ignoreTLSErrors);

    if (parameters.proxySettings.mode != SoupNetworkProxySettings::Mode::Default)
        setProxySettings(parameters.proxySettings);

    if (!parameters.cookiePersistentStoragePath.isEmpty())
        setCookiePersistentStorage(parameters.cookiePersistentStoragePath, parameters.cookiePersistentStorageType);
    else
        m_networkSession->setCookieJar(storageSession->cookieStorage());

    if (!parameters.hstsStorageDirectory.isEmpty())
        m_networkSession->setHSTSPersistentStorage(parameters.hstsStorageDirectory);

#if USE(SUMMIT)
    // The settings may have come before the session (a network process
    // launched again sends them first).
    if (auto json = networkProcess.torSettingsSoup(m_sessionID); !json.isEmpty())
        setTorSettingsSummit(json);
#endif
}

NetworkSessionSoup::~NetworkSessionSoup() = default;

SoupSession* NetworkSessionSoup::soupSession() const
{
    return m_networkSession->soupSession();
}

void NetworkSessionSoup::setCookiePersistentStorage(const String& storagePath, SoupCookiePersistentStorageType storageType)
{
    CheckedPtr storageSession = networkStorageSession();
    if (!storageSession)
        return;

    GRefPtr<SoupCookieJar> jar;
    switch (storageType) {
    case SoupCookiePersistentStorageType::Text:
        jar = adoptGRef(soup_cookie_jar_text_new(makeUTF8CString(storagePath).legacyCStringPointer(), FALSE));
        break;
    case SoupCookiePersistentStorageType::SQLite:
        jar = adoptGRef(soup_cookie_jar_db_new(makeUTF8CString(storagePath).legacyCStringPointer(), FALSE));
        break;
    }
    storageSession->setCookieStorage(WTF::move(jar));

    m_networkSession->setCookieJar(storageSession->cookieStorage());
}

void NetworkSessionSoup::clearCredentials(WallTime)
{
    soup_auth_manager_clear_cached_credentials(SOUP_AUTH_MANAGER(soup_session_get_feature(soupSession(), SOUP_TYPE_AUTH_MANAGER)));
}

bool NetworkSessionSoup::hasCompressionDictionarySupport() const
{
#if HAVE(SOUP_COMPRESSION_DICTIONARY_SUPPORT)
    return true;
#else
    return false;
#endif
}

RefPtr<WebSocketTask> NetworkSessionSoup::createWebSocketTask(WebPageProxyIdentifier webPageProxyID, std::optional<FrameIdentifier> frameID, std::optional<PageIdentifier> pageID, NetworkSocketChannel& channel, const ResourceRequest& originalRequest, const String& protocol, const ClientOrigin& clientOrigin, bool, bool, OptionSet<WebCore::AdvancedPrivacyProtections>, StoredCredentialsPolicy, IsInitiatedByWorker isInitiatedByWorker)
{
#if USE(SUMMIT)
    // Onion names only through tor (#357); no Referer from an onion page to
    // another host.
    if (isOnionHostSummit(originalRequest.url().host()) && !isTorSummit())
        return nullptr;
    ResourceRequest request = originalRequest;
    stripOnionReferrerSummit(request);
    URL topURL = clientOrigin.topOrigin.isNull() ? URL() : clientOrigin.topOrigin.toURL();
#else
    UNUSED_PARAM(clientOrigin);
    const ResourceRequest& request = originalRequest;
#endif
    GRefPtr<SoupMessage> soupMessage = request.createSoupMessage(blobRegistry());
    if (!soupMessage)
        return nullptr;

    if (request.url().protocolIs("wss"_s)) {
        g_signal_connect(soupMessage.get(), "accept-certificate", G_CALLBACK(+[](SoupMessage* message, GTlsCertificate* certificate, GTlsCertificateFlags errors,  NetworkSessionSoup* session) -> gboolean {
            if (DeprecatedGlobalSettings::allowsAnySSLCertificate())
                return TRUE;

            return !session->soupNetworkSession().checkTLSErrors(soup_message_get_uri(message), certificate, errors);
        }), this);
    }

    bool shouldBlockCookies = RegistrableDomain(request.firstPartyForCookies()).isEmpty()
        || protect(networkStorageSession())->shouldBlockCookies(request, frameID, webPageProxyID, protect(NetworkProcess::singleton())->shouldRelaxThirdPartyCookieBlockingForPage(webPageProxyID), WebCore::IsKnownCrossSiteTracker::No);
    if (shouldBlockCookies)
        soup_message_disable_feature(soupMessage.get(), SOUP_TYPE_COOKIE_JAR);

#if USE(SUMMIT)
    return WebSocketTask::create(channel, request, soupSessionForSummit(request.url(), topURL), soupMessage.get(), protocol);
#else
    return WebSocketTask::create(channel, request, soupSession(), soupMessage.get(), protocol);
#endif
}

void NetworkSessionSoup::setIgnoreTLSErrors(bool ignoreTLSErrors)
{
    m_networkSession->setIgnoreTLSErrors(ignoreTLSErrors);
}

void NetworkSessionSoup::allowSpecificHTTPSCertificateForHost(const CertificateInfo& certificateInfo, const String& host)
{
    m_networkSession->allowSpecificHTTPSCertificateForHost(certificateInfo, host);
}

void NetworkSessionSoup::setProxySettings(const SoupNetworkProxySettings& settings)
{
#if USE(SUMMIT)
    // A Tor session's own session stays on the closed port (setTorSettingsSummit).
    if (isTorSummit())
        return;
#endif
    m_networkSession->setProxySettings(settings);
}

#if USE(SUMMIT)
// A loopback port nothing listens on: a Tor session's requests fail there
// while tor is not ready, and anything that would use the session's own
// SoupSession instead of a site's can never leave outside tor.
static constexpr uint16_t closedTorPortSummit = 1;

static SoupNetworkProxySettings torProxySummit(uint16_t port, const String& site, const String& password)
{
    StringBuilder url;
    url.append("socks5://"_s);
    if (!site.isEmpty()) {
        GUniquePtr<char> user(g_uri_escape_string(site.utf8().legacyCStringPointer(), nullptr, FALSE));
        GUniquePtr<char> escapedPassword(g_uri_escape_string(password.utf8().legacyCStringPointer(), nullptr, FALSE));
        url.append(String::fromLatin1(user.get()), ':', String::fromLatin1(escapedPassword.get()), '@');
    }
    url.append("127.0.0.1:"_s, port ? port : closedTorPortSummit);
    // No ignored hosts: localhost goes to tor too, which refuses it.
    return SoupNetworkProxySettings(SoupNetworkProxySettings::Mode::Custom, url.toString().utf8(), { }, { });
}

void NetworkSessionSoup::setTorSettingsSummit(const String& json)
{
    TorSummit settings;
    if (auto value = JSON::Value::parseJSON(json)) {
        if (auto object = value->asObject()) {
            if (auto tor = object->getObject("tor"_s)) {
                settings.enabled = true;
                settings.secret = tor->getString("isolation"_s);
                if (auto sites = tor->getObject("sites"_s)) {
                    for (auto& [host, value] : *sites) {
                        auto generation = value->asString();
                        if (generation.isNull()) {
                            if (auto number = value->asInteger())
                                generation = String::number(*number);
                        }
                        // The application names a page's host; circuits are
                        // per site (the registrable domain), so its key is
                        // the site's. Later requests have higher numbers: the
                        // highest wins.
                        auto site = torSiteSummit(URL { makeString("https://"_s, host, '/') }, { });
                        auto existing = settings.generations.get(site);
                        if (existing.isEmpty() || parseInteger<uint64_t>(generation).value_or(0) > parseInteger<uint64_t>(existing).value_or(0))
                            settings.generations.set(site, generation);
                    }
                }
                if (auto proxy = object->getObject("proxy"_s)) {
                    auto socks = proxy->getString("socks"_s);
                    if (size_t colon = socks.reverseFind(':'); colon != notFound)
                        settings.port = parseInteger<uint16_t>(StringView(socks).substring(colon + 1)).value_or(0);
                }
            }
        }
    }
    if (!json.isEmpty() && !settings.enabled)
        RELEASE_LOG_ERROR(Network, "Summit: Tor settings that are not Tor's; the session stays closed");

    if (!settings.enabled && json.isEmpty()) {
        bool wasTor = m_torSummit.enabled;
        m_torSummit = { };
        if (wasTor)
            m_networkSession->setProxySettings(SoupNetworkProxySettings(SoupNetworkProxySettings::Mode::NoProxy));
        return;
    }
    // Malformed settings close the session rather than open it.
    settings.enabled = true;

    if (settings.port == m_torSummit.port && settings.secret == m_torSummit.secret) {
        // New circuits for the sites whose generation changed ("New Tor
        // Connection for This Site"): their sessions, and connections, go.
        settings.sites = WTF::move(m_torSummit.sites);
        settings.sites.removeIf([&](auto& entry) {
            return settings.generations.get(entry.key) != m_torSummit.generations.get(entry.key);
        });
    }
    // Otherwise tor restarted (another port) or the session is new: every
    // site's session is dropped with m_torSummit's.
    m_torSummit = WTF::move(settings);
    m_networkSession->setProxySettings(torProxySummit(0, { }, { }));
    RELEASE_LOG(Network, "Summit: Tor session %" PRIu64 " on port %u, %u sites with circuits", m_sessionID.toUInt64(), m_torSummit.port, m_torSummit.generations.size());
}

SoupSession* NetworkSessionSoup::soupSessionForSummit(const URL& url, const URL& firstPartyForCookies)
{
    if (!m_torSummit.enabled)
        return soupSession();
    auto site = torSiteSummit(url, firstPartyForCookies);
    auto& session = m_torSummit.sites.ensure(site, [&] {
        auto session = makeUnique<SoupNetworkSession>(m_sessionID);
        if (CheckedPtr storageSession = networkStorageSession())
            session->setCookieJar(storageSession->cookieStorage());
        auto generation = m_torSummit.generations.get(site);
        session->setProxySettings(torProxySummit(m_torSummit.port, site, makeString(m_torSummit.secret, '-', generation.isEmpty() ? "0"_s : generation)));
        return session;
    }).iterator->value;
    return session->soupSession();
}

bool NetworkSessionSoup::isOnionHostSummit(StringView host)
{
    if (host.endsWith('.'))
        host = host.left(host.length() - 1);
    return host.endsWithIgnoringASCIICase(".onion"_s) || equalLettersIgnoringASCIICase(host, "onion"_s);
}

String NetworkSessionSoup::torSiteSummit(const URL& url, const URL& firstPartyForCookies)
{
    const URL& top = firstPartyForCookies.protocolIsInHTTPFamily() && !firstPartyForCookies.host().isEmpty() ? firstPartyForCookies : url;
    if (top.host().isEmpty())
        return "--unknown--"_s;
    RegistrableDomain site { top };
    return site.isEmpty() ? top.host().convertToASCIILowercase() : site.string();
}

ResourceError NetworkSessionSoup::onionBlockedErrorSummit(const URL& url)
{
    return ResourceError { "SummitOnion"_s, 1, url, "Onion sites open only in Tor tabs"_s };
}

void NetworkSessionSoup::stripOnionReferrerSummit(ResourceRequest& request)
{
    auto leaves = [&](const String& value) {
        URL from { value };
        return from.isValid() && isOnionHostSummit(from.host()) && !equalIgnoringASCIICase(from.host(), request.url().host());
    };
    if (auto referrer = request.httpReferrer(); !referrer.isEmpty() && leaves(referrer))
        request.clearHTTPReferrer();
    if (auto origin = request.httpOrigin(); !origin.isEmpty() && origin != "null"_s && leaves(origin))
        request.setHTTPOrigin("null"_s);
}
#endif

} // namespace WebKit
