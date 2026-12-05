/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if PLATFORM(HAIKU) && USE(SUMMIT)

#include <wtf/HashMap.h>
#include <wtf/Lock.h>
#include <wtf/ThreadSafeRefCounted.h>
#include <wtf/URL.h>
#include <wtf/Vector.h>
#include <wtf/text/StringHash.h>
#include <wtf/text/WTFString.h>

#include <curl/curl.h>
#include <sys/socket.h>

namespace WebCore {

class CurlHandle;
class HTTPHeaderMap;
class ResourceError;

// Removes the Referer, and nulls the Origin, of a request from an onion site
// to another host (#331).
WEBCORE_EXPORT void stripOnionReferrerHaiku(HTTPHeaderMap&, const URL& destination);

// The network settings of one network session (a profile, a container, a
// private session), which the application gives as JSON through
// BWebKitContext::SetNetworkSettings (Summit #325, #327, #329, #338):
//
// {"proxy": {"mode": "system" | "none" | "manual",
//            "http": "host:port", "https": "host:port", "socks": "host:port",
//            "socksResolves": true, "bypass": "localhost,.example.com",
//            "user": "...", "password": "..."},
//  "dns": {"mode": "system" | "automatic" | "secure",
//          "url": "https://dns.example/dns-query", "bootstrap": ["192.0.2.1"]},
//  "partition": true,   // third-party network state per top-level site
//  "gpc": true,         // Sec-GPC: 1 on every request
//  "tor": {"isolation": "secret", "sites": {"example.com": "2"}}}
//
// "tor" makes it the session of Tor windows (Summit #330): everything goes
// through the SOCKS proxy (tor's port), localhost too, with the proxy
// resolving every name; each top-level site gets SOCKS credentials of its
// own (user: the site, password: the secret and the site's generation), so
// tor gives each site its own circuit (IsolateSOCKSAuth); a new generation
// is a new circuit. Only this session loads .onion names: every other one
// refuses them before any lookup (RFC 7686, #331).
//
// Requests and WebSocket streams of the session apply them to their libcurl
// handle (apply()): the proxy, DNS over HTTPS, and the connection, TLS
// session and DNS caches they may share. Without settings (an application
// that never set any) libcurl's process-wide defaults stay.
class CurlNetworkSettingsHaiku : public ThreadSafeRefCounted<CurlNetworkSettingsHaiku> {
public:
    WEBCORE_EXPORT static RefPtr<CurlNetworkSettingsHaiku> create(uint64_t sessionKey, bool isDefaultSession, const String& json);

    enum class ProxyMode : uint8_t { System, None, Manual };
    enum class DNSMode : uint8_t { System, Automatic, Secure };
    enum class Use : uint8_t { Request, Stream };

    // Sets up handle for a transfer to url: the session's proxy, DNS and
    // caches; partition is the top-level site of a third-party request
    // (empty for the site's own requests, and when partitioning is off).
    // Returns whether names are looked up through DNS over HTTPS.
    // topSite is the request's top-level site (isolationSiteFor), for the
    // SOCKS credentials of a Tor session.
    bool apply(CurlHandle&, const URL&, const String& partition, Use, bool withoutSecureDNS = false, const String& topSite = { }) const;

    // The session of Tor windows (#330).
    bool isTorHaiku() const { return m_tor; }
    // The site a request's circuit belongs to: the registrable domain (or
    // host) of its top-level document, else of the request itself.
    WEBCORE_EXPORT static String isolationSiteFor(const URL& url, const URL& firstPartyForCookies);
    // A name under .onion (RFC 7686).
    WEBCORE_EXPORT static bool isOnionHost(StringView host);
    // Whether a session may connect to url: .onion only in a Tor session.
    WEBCORE_EXPORT static bool allowsHost(const CurlNetworkSettingsHaiku*, const URL&);
    // The error of a request to .onion outside a Tor session (domain
    // "SummitOnion"), which the browser shows as "Open in a Tor Window".
    WEBCORE_EXPORT static ResourceError onionBlockedError(const URL&);

    // A third-party request's partition: the registrable domain of the top
    // site when the request goes to another site and partitioning is on.
    WEBCORE_EXPORT String partitionFor(const URL& url, const URL& firstPartyForCookies) const;
    // Where the session's HTTP/3 origins are kept apart (#414): its key and
    // the partition (CurlContext::forgetHttp3OriginsHaiku).
    String http3ScopeHaiku(const String& partition) const;

    bool partitionsNetworkState() const { return m_partitions; }
    // The profile's own session ("processDefault"): requests outside any
    // session follow it (setProcessDefaultHaiku).
    bool isProcessDefaultHaiku() const { return m_isProcessDefault; }
    bool sendsGlobalPrivacyControl() const { return m_sendsGPC; }
    WEBCORE_EXPORT bool usesProxy(const URL&) const;
    WEBCORE_EXPORT bool proxyResolvesNames(const URL&) const;
    DNSMode dnsMode() const { return m_dnsMode; }
    // Whether a request to host would use DNS over HTTPS (not single-label
    // names, .local, localhost, names in the hosts file, names a proxy
    // resolves).
    WEBCORE_EXPORT bool usesSecureDNS(const URL&) const;
    // The addresses of host as the session looks names up (DNS over HTTPS
    // when usesSecureDNS(), else the system's resolver), for what connects
    // by itself (WebTransport, WebRTC, #412, #413). Nothing connects to
    // them; blocks: never on the main thread. Empty when not found.
    using ResolvedAddress = std::pair<sockaddr_storage, socklen_t>;
    WEBCORE_EXPORT Vector<ResolvedAddress> resolveHaiku(const String& host, uint16_t port) const;

    // Credentials the user gave for the proxy (407).
    WEBCORE_EXPORT void setProxyCredential(const String& user, const String& password);

    // apply() for a libcurl handle of the process's own (the media player's
    // range requests, DNS prefetch, push subscriptions, WebAuthn's well-known
    // files): the proxy and DNS over HTTPS, and Sec-GPC added to headers.
    // Returns the CURLOPT_RESOLVE list to free after the transfer, or null.
    // In a Tor session the circuit is the top-level site's (firstParty, when
    // known), as for the network process's requests (#330).
    WEBCORE_EXPORT curl_slist* applyToPlainHandle(CURL*, const URL&, curl_slist*& headers, const URL& firstParty = { }) const;

    // The settings of those requests: a web process's session's (the UI
    // process sends them), the default session's in the network and UI
    // processes. Null: libcurl's defaults.
    WEBCORE_EXPORT static void setProcessDefaultHaiku(RefPtr<CurlNetworkSettingsHaiku>&&);
    WEBCORE_EXPORT static RefPtr<CurlNetworkSettingsHaiku> processDefaultHaiku();

    // Every session's settings were replaced: requests started from now on
    // see the new ones.
    WEBCORE_EXPORT static void setAnyPartitioningHaiku(bool);
    WEBCORE_EXPORT static bool anyPartitioningHaiku();

    // The error of a request a chosen DNS over HTTPS provider could not
    // resolve ("secure DNS is unavailable"); not fallen back to the system.
    static ResourceError secureDNSUnavailableError(const URL&, const String& detail);
    WEBCORE_EXPORT static bool isSecureDNSUnavailableError(const ResourceError&);

private:
    CurlNetworkSettingsHaiku() = default;
    String proxyFor(const URL&) const;
    bool bypassesProxy(const URL&) const;

    uint64_t m_sessionKey { 0 };
    bool m_isDefaultSession { true };
    ProxyMode m_proxyMode { ProxyMode::System };
    String m_httpProxy;
    String m_httpsProxy;
    String m_socksProxy;
    bool m_socksResolves { true };
    // The HTTP proxies are reached over TLS (https://, as Proton VPN's
    // extension sets them, #333).
    bool m_proxyTLS { false };
    Vector<String> m_bypass;
    mutable Lock m_credentialLock;
    String m_proxyUser WTF_GUARDED_BY_LOCK(m_credentialLock);
    String m_proxyPassword WTF_GUARDED_BY_LOCK(m_credentialLock);
    DNSMode m_dnsMode { DNSMode::System };
    String m_dohURL;
    String m_dohHost;
    String m_dohBootstrap;
    bool m_partitions { false };
    bool m_sendsGPC { false };
    bool m_isProcessDefault { false };
    bool m_tor { false };
    String m_torSecret;
    HashMap<String, String> m_torSites;
};

// The caches one partition's handles share (#327): DNS answers, TLS session
// tickets and, for requests (not WebSocket streams, which run on their own
// thread), the connection pool, so a third party's connection, ticket or
// lookup made under one top-level site is never reused under another, and a
// private session or container shares none of the profile's. The default
// session's own requests keep CurlContext's process-wide share handle and
// the scheduler's pool. Kept while used, and for a while after: least
// recently used partitions beyond a limit are let go, closing their idle
// connections.
class CurlPartitionShareHaiku : public ThreadSafeRefCounted<CurlPartitionShareHaiku> {
public:
    static Ref<CurlPartitionShareHaiku> get(uint64_t sessionKey, const String& partition, bool sharesConnections);
    // Forgets a session's partitions (its settings changed: a new proxy
    // must not reuse connections made without it).
    static void forgetSession(uint64_t sessionKey);
    ~CurlPartitionShareHaiku();
    CURLSH* handle() const { return m_share; }

private:
    explicit CurlPartitionShareHaiku(bool sharesConnections);
    static void lock(CURL*, curl_lock_data, curl_lock_access, void*);
    static void unlock(CURL*, curl_lock_data, void*);

    CURLSH* m_share { nullptr };
    Lock m_locks[CURL_LOCK_DATA_LAST];
};

} // namespace WebCore

#endif // PLATFORM(HAIKU) && USE(SUMMIT)
