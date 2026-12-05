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

#pragma once

#include "NetworkSession.h"
#include "SoupCookiePersistentStorageType.h"
#include "WebPageProxyIdentifier.h"
#include <wtf/TZoneMalloc.h>
#if USE(SUMMIT)
#include <wtf/HashMap.h>
#include <wtf/glib/GRefPtr.h>
#include <wtf/text/StringHash.h>
#endif

typedef struct _SoupSession SoupSession;

namespace WebCore {
class CertificateInfo;
class ResourceError;
class ResourceRequest;
class SoupNetworkSession;
struct SoupNetworkProxySettings;
}

namespace WebKit {

class NetworkSocketChannel;
class WebSocketTask;
struct NetworkSessionCreationParameters;

class NetworkSessionSoup final : public NetworkSession {
    WTF_MAKE_TZONE_ALLOCATED(NetworkSessionSoup);
    WTF_OVERRIDE_DELETE_FOR_CHECKED_PTR(NetworkSessionSoup);
public:
    static std::unique_ptr<NetworkSession> create(const NetworkSessionCreationParameters& parameters)
    {
        return makeUnique<NetworkSessionSoup>(parameters);
    }
    NetworkSessionSoup(const NetworkSessionCreationParameters&);
    ~NetworkSessionSoup();

    WebCore::SoupNetworkSession& soupNetworkSession() const { return *m_networkSession; }
    SoupSession* soupSession() const;

    void setCookiePersistentStorage(const String& storagePath, SoupCookiePersistentStorageType);

    void setPersistentCredentialStorageEnabled(bool enabled) { m_persistentCredentialStorageEnabled = enabled; }
    bool persistentCredentialStorageEnabled() const { return m_persistentCredentialStorageEnabled; }

    void setIgnoreTLSErrors(bool);
    void allowSpecificHTTPSCertificateForHost(const WebCore::CertificateInfo&, const String&);
    void setProxySettings(const WebCore::SoupNetworkProxySettings&);

#if USE(SUMMIT)
    // Summit's Tor session (Tor tabs on Android and Linux, #357), as
    // CurlNetworkSettingsHaiku's on air/OS (#330, #331). The settings are
    // tor::EngineSettingsJSON's: {"proxy": {"socks": "127.0.0.1:PORT"},
    // "tor": {"isolation": SECRET, "sites": {SITE: GENERATION}}}; empty ends
    // it. Every request then goes through tor's SOCKS port with the name
    // resolved by tor, each top-level site with SOCKS credentials of its own
    // (user: the site, password: the secret and the site's generation), so
    // that tor gives each site its own circuits (IsolateSOCKSAuth). libsoup
    // pools connections per host whatever the proxy credentials, so each site
    // has a SoupSession of its own, sharing the session's cookie jar. Port 0
    // (tor not ready) is a closed loopback port: nothing loads.
    void setTorSettingsSummit(const String& json);
    bool isTorSummit() const { return m_torSummit.enabled; }
    // The SoupSession a request to url under the top-level firstParty goes
    // through: the site's in a Tor session, else the session's own.
    SoupSession* soupSessionForSummit(const URL&, const URL& firstPartyForCookies);

    // A name under .onion (RFC 7686).
    static bool isOnionHostSummit(StringView host);
    // The site a request's circuit belongs to: the registrable domain (or
    // host) of its top-level document, else of the request itself.
    static String torSiteSummit(const URL&, const URL& firstPartyForCookies);
    // The error of a request to .onion outside the Tor session (domain
    // "SummitOnion"), which the browser shows as "Open in a Tor tab".
    static WebCore::ResourceError onionBlockedErrorSummit(const URL&);
    // A request from an onion site to another host carries no Referer, and
    // Origin: null.
    static void stripOnionReferrerSummit(WebCore::ResourceRequest&);
#endif

private:
    RefPtr<WebSocketTask> createWebSocketTask(WebPageProxyIdentifier, std::optional<WebCore::FrameIdentifier>, std::optional<WebCore::PageIdentifier>, NetworkSocketChannel&, const WebCore::ResourceRequest&, const String& protocol, const WebCore::ClientOrigin&, bool, bool, OptionSet<WebCore::AdvancedPrivacyProtections>, WebCore::StoredCredentialsPolicy, WebCore::IsInitiatedByWorker) final;
    void clearCredentials(WallTime) final;
    bool hasCompressionDictionarySupport() const final;

    const std::unique_ptr<WebCore::SoupNetworkSession> m_networkSession;
    bool m_persistentCredentialStorageEnabled { true };
#if USE(SUMMIT)
    struct TorSummit {
        bool enabled { false };
        uint16_t port { 0 };
        String secret;
        HashMap<String, String> generations;
        HashMap<String, std::unique_ptr<WebCore::SoupNetworkSession>> sites;
    };
    TorSummit m_torSummit;
#endif
};

} // namespace WebKit
