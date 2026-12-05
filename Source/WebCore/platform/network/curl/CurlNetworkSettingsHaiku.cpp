/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "CurlNetworkSettingsHaiku.h"

#if PLATFORM(HAIKU) && USE(SUMMIT)

#include "CurlContext.h"
#include "HTTPHeaderMap.h"
#include "HTTPHeaderNames.h"
#include "RegistrableDomain.h"
#include "ResourceError.h"
#include <atomic>
#include <netdb.h>
#include <sys/stat.h>
#include <wtf/HashMap.h>
#include <wtf/HashSet.h>
#include <wtf/JSONValues.h>
#include <wtf/MonotonicTime.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringToIntegerConversion.h>

namespace WebCore {

static std::atomic<bool> s_anyPartitioning { false };

void CurlNetworkSettingsHaiku::setAnyPartitioningHaiku(bool partitions)
{
    s_anyPartitioning.store(partitions, std::memory_order_relaxed);
}

bool CurlNetworkSettingsHaiku::anyPartitioningHaiku()
{
    return s_anyPartitioning.load(std::memory_order_relaxed);
}

// "host:port" (or "[v6]:port"); a missing port takes defaultPort.
static String hostAndPort(const String& value, unsigned defaultPort)
{
    auto trimmed = value.trim(isASCIIWhitespace<char16_t>);
    if (trimmed.isEmpty())
        return { };
    if (trimmed.contains("://"_s)) {
        // Given as a URL: its host and port.
        URL url { trimmed };
        if (!url.isValid() || url.host().isEmpty())
            return { };
        return makeString(url.host(), ':', url.port().value_or(defaultPort));
    }
    auto colon = trimmed.reverseFind(':');
    bool bracketed = trimmed.startsWith('[');
    if (colon != notFound && (!bracketed || trimmed.find(']') < colon) && (bracketed || trimmed.find(':') == colon)) {
        if (parseInteger<uint16_t>(StringView(trimmed).substring(colon + 1)))
            return trimmed;
        return { };
    }
    return makeString(trimmed, ':', defaultPort);
}

RefPtr<CurlNetworkSettingsHaiku> CurlNetworkSettingsHaiku::create(uint64_t sessionKey, bool isDefaultSession, const String& json)
{
    RefPtr settings = adoptRef(*new CurlNetworkSettingsHaiku);
    settings->m_sessionKey = sessionKey;
    settings->m_isDefaultSession = isDefaultSession;
    auto value = JSON::Value::parseJSON(json);
    RefPtr object = value ? value->asObject() : nullptr;
    if (!object)
        return settings;

    if (RefPtr proxy = object->getObject("proxy"_s)) {
        auto mode = proxy->getString("mode"_s);
        if (mode == "none"_s)
            settings->m_proxyMode = ProxyMode::None;
        else if (mode == "manual"_s) {
            settings->m_proxyMode = ProxyMode::Manual;
            settings->m_httpProxy = hostAndPort(proxy->getString("http"_s), 8080);
            settings->m_httpsProxy = hostAndPort(proxy->getString("https"_s), 8080);
            settings->m_socksProxy = hostAndPort(proxy->getString("socks"_s), 1080);
            settings->m_socksResolves = proxy->getBoolean("socksResolves"_s).value_or(true);
            settings->m_proxyTLS = proxy->getBoolean("tls"_s).value_or(false);
            for (auto entry : StringView(proxy->getString("bypass"_s)).split(',')) {
                auto name = entry.trim(isASCIIWhitespace<char16_t>).convertToASCIILowercase();
                if (!name.isEmpty())
                    settings->m_bypass.append(WTF::move(name));
            }
            Locker locker { settings->m_credentialLock };
            settings->m_proxyUser = proxy->getString("user"_s);
            settings->m_proxyPassword = proxy->getString("password"_s);
            if (settings->m_httpProxy.isEmpty() && settings->m_httpsProxy.isEmpty() && settings->m_socksProxy.isEmpty())
                settings->m_proxyMode = ProxyMode::None;
        }
    }

    if (RefPtr dns = object->getObject("dns"_s)) {
        auto mode = dns->getString("mode"_s);
        URL url { dns->getString("url"_s) };
        if ((mode == "automatic"_s || mode == "secure"_s) && url.protocolIs("https"_s) && !url.host().isEmpty()) {
            settings->m_dnsMode = mode == "secure"_s ? DNSMode::Secure : DNSMode::Automatic;
            settings->m_dohURL = url.string();
            settings->m_dohHost = url.host().convertToASCIILowercase();
            // The provider's own name is not looked up through the system:
            // its known addresses (CURLOPT_RESOLVE "host:443:a,b").
            if (RefPtr bootstrap = dns->getArray("bootstrap"_s)) {
                StringBuilder addresses;
                for (auto& item : *bootstrap) {
                    auto address = item->asString();
                    if (address.isEmpty() || address.contains(',') || address.contains(' '))
                        continue;
                    if (!addresses.isEmpty())
                        addresses.append(',');
                    bool v6 = address.contains(':');
                    addresses.append(v6 ? "["_s : ""_s, address, v6 ? "]"_s : ""_s);
                }
                if (!addresses.isEmpty())
                    settings->m_dohBootstrap = makeString(settings->m_dohHost, ':', url.port().value_or(443), ':', addresses.toString());
            }
        }
    }

    settings->m_partitions = object->getBoolean("partition"_s).value_or(false);
    settings->m_sendsGPC = object->getBoolean("gpc"_s).value_or(false);
    settings->m_isProcessDefault = object->getBoolean("processDefault"_s).value_or(false);
    if (RefPtr tor = object->getObject("tor"_s); tor && settings->m_proxyMode == ProxyMode::Manual && !settings->m_socksProxy.isEmpty()) {
        // Only tor's SOCKS port, resolving every name; no secure DNS, never
        // the process's default.
        settings->m_tor = true;
        settings->m_httpProxy = { };
        settings->m_httpsProxy = { };
        settings->m_socksResolves = true;
        settings->m_bypass.clear();
        settings->m_dnsMode = DNSMode::System;
        settings->m_dohURL = { };
        settings->m_isProcessDefault = false;
        settings->m_torSecret = tor->getString("isolation"_s);
        if (RefPtr sites = tor->getObject("sites"_s)) {
            for (auto& key : sites->keys()) {
                auto generation = sites->getString(key);
                if (generation.isEmpty()) {
                    if (auto number = sites->getInteger(key))
                        generation = String::number(*number);
                }
                // The application names a page's host; circuits are per
                // site (the registrable domain), so its key is the site's.
                // Later requests have higher numbers: the highest wins.
                auto site = isolationSiteFor(URL { makeString("https://"_s, key, '/') }, { });
                auto existing = settings->m_torSites.get(site);
                if (existing.isEmpty() || parseInteger<uint64_t>(generation).value_or(0) > parseInteger<uint64_t>(existing).value_or(0))
                    settings->m_torSites.set(site, generation);
            }
        }
    }
    // Summit's profile is a persistent session of its own, not WebKit's
    // default one: its first-party requests keep the process-wide pool too.
    if (settings->m_isProcessDefault)
        settings->m_isDefaultSession = true;
    return settings;
}

void CurlNetworkSettingsHaiku::setProxyCredential(const String& user, const String& password)
{
    Locker locker { m_credentialLock };
    m_proxyUser = user;
    m_proxyPassword = password;
}

bool CurlNetworkSettingsHaiku::bypassesProxy(const URL& url) const
{
    // A Tor session sends everything to tor: a page must not reach the
    // machine's or the network's own servers around it.
    if (m_tor)
        return false;
    auto host = url.host().convertToASCIILowercase();
    if (host == "localhost"_s || host == "127.0.0.1"_s || host == "::1"_s || host == "[::1]"_s)
        return true;
    for (auto& entry : m_bypass) {
        if (entry == "*"_s)
            return true;
        if (entry.startsWith('.')) {
            if (host.endsWith(entry) || host == StringView(entry).substring(1))
                return true;
        } else if (entry.startsWith("*."_s)) {
            if (host.endsWith(StringView(entry).substring(1)) || host == StringView(entry).substring(2))
                return true;
        } else if (host == entry || host.endsWith(makeString('.', entry)))
            return true;
    }
    return false;
}

String CurlNetworkSettingsHaiku::proxyFor(const URL& url) const
{
    if (m_proxyMode != ProxyMode::Manual || bypassesProxy(url))
        return { };
    // A SOCKS proxy carries everything; otherwise https (and wss) go to the
    // HTTPS proxy, falling back to the HTTP one, as Firefox's manual set-up.
    bool secure = url.protocolIs("https"_s) || url.protocolIs("wss"_s);
    if (!m_socksProxy.isEmpty() && (m_httpProxy.isEmpty() || (secure && m_httpsProxy.isEmpty())))
        return makeString(m_socksResolves ? "socks5h://"_s : "socks5://"_s, m_socksProxy);
    auto scheme = m_proxyTLS ? "https://"_s : "http://"_s;
    if (secure && !m_httpsProxy.isEmpty())
        return makeString(scheme, m_httpsProxy);
    if (!m_httpProxy.isEmpty())
        return makeString(scheme, m_httpProxy);
    if (!m_socksProxy.isEmpty())
        return makeString(m_socksResolves ? "socks5h://"_s : "socks5://"_s, m_socksProxy);
    return { };
}

bool CurlNetworkSettingsHaiku::usesProxy(const URL& url) const
{
    return !proxyFor(url).isEmpty();
}

bool CurlNetworkSettingsHaiku::proxyResolvesNames(const URL& url) const
{
    auto proxy = proxyFor(url);
    return !proxy.isEmpty() && !proxy.startsWith("socks5://"_s);
}

// Names the system's hosts file gives: looked up there, not over DNS.
static bool isInHostsFile(const String& host)
{
    static Lock lock;
    static NeverDestroyed<HashSet<String>> names;
    static MonotonicTime checkedAt;
    static time_t modified = 0;
    Locker locker { lock };
    auto now = MonotonicTime::now();
    if (now - checkedAt > 10_s) {
        checkedAt = now;
        const char* paths[] = { "/boot/system/settings/network/hosts", "/etc/hosts" };
        for (auto* path : paths) {
            struct stat info;
            if (stat(path, &info))
                continue;
            if (info.st_mtime != modified) {
                modified = info.st_mtime;
                names->clear();
                if (FILE* file = fopen(path, "r")) {
                    char line[1024];
                    while (fgets(line, sizeof(line), file)) {
                        if (char* comment = strchr(line, '#'))
                            *comment = 0;
                        bool first = true;
                        for (char* token = strtok(line, " \t\r\n"); token; token = strtok(nullptr, " \t\r\n")) {
                            if (!first)
                                names->add(String::fromLatin1(token).convertToASCIILowercase());
                            first = false;
                        }
                    }
                    fclose(file);
                }
            }
            break;
        }
    }
    return names->contains(host);
}

static bool isIPAddressLiteral(StringView host)
{
    if (host.startsWith('['))
        return true;
    bool sawDigit = false;
    for (auto character : host.codeUnits()) {
        if (isASCIIDigit(character))
            sawDigit = true;
        else if (character != '.')
            return false;
    }
    return sawDigit;
}

bool CurlNetworkSettingsHaiku::usesSecureDNS(const URL& url) const
{
    if (m_dnsMode == DNSMode::System || m_dohURL.isEmpty())
        return false;
    // A proxy that resolves names gets them; DNS from here would go around
    // the proxy (#329). A socks5:// one (names resolved here) does not, and
    // the session's provider still answers (#413).
    if (proxyResolvesNames(url))
        return false;
    auto host = url.host().convertToASCIILowercase();
    if (host.isEmpty() || isIPAddressLiteral(host) || !host.contains('.'))
        return false;
    if (host == "localhost"_s || host.endsWith(".localhost"_s) || host.endsWith(".local"_s) || host.endsWith(".internal"_s)
        || host.endsWith(".home.arpa"_s) || host.endsWith(".lan"_s))
        return false;
    // The provider itself comes from its known addresses.
    if (host == m_dohHost)
        return false;
    return !isInHostsFile(host);
}

String CurlNetworkSettingsHaiku::http3ScopeHaiku(const String& partition) const
{
    return makeString(m_sessionKey, ' ', partition);
}

String CurlNetworkSettingsHaiku::partitionFor(const URL& url, const URL& firstPartyForCookies) const
{
    if (!m_partitions || firstPartyForCookies.isEmpty() || !firstPartyForCookies.protocolIsInHTTPFamily())
        return { };
    RegistrableDomain top { firstPartyForCookies };
    if (top.isEmpty() || top.matches(url))
        return { };
    return top.string();
}

bool CurlNetworkSettingsHaiku::isOnionHost(StringView host)
{
    if (host.endsWith('.'))
        host = host.left(host.length() - 1);
    return host.endsWithIgnoringASCIICase(".onion"_s) || equalLettersIgnoringASCIICase(host, "onion"_s);
}

void stripOnionReferrerHaiku(HTTPHeaderMap& headers, const URL& url)
{
    auto leaves = [&](const String& value) {
        URL from { value };
        return from.isValid() && CurlNetworkSettingsHaiku::isOnionHost(from.host())
            && !equalIgnoringASCIICase(from.host(), url.host());
    };
    if (auto referrer = headers.get(HTTPHeaderName::Referer); !referrer.isEmpty() && leaves(referrer))
        headers.remove(HTTPHeaderName::Referer);
    if (auto origin = headers.get(HTTPHeaderName::Origin); !origin.isEmpty() && origin != "null"_s && leaves(origin))
        headers.set(HTTPHeaderName::Origin, "null"_s);
}

bool CurlNetworkSettingsHaiku::allowsHost(const CurlNetworkSettingsHaiku* settings, const URL& url)
{
    return !isOnionHost(url.host()) || (settings && settings->m_tor);
}

ResourceError CurlNetworkSettingsHaiku::onionBlockedError(const URL& url)
{
    return ResourceError { "SummitOnion"_s, 1, url, "Onion sites open only in Tor windows"_s };
}

String CurlNetworkSettingsHaiku::isolationSiteFor(const URL& url, const URL& firstPartyForCookies)
{
    const URL& top = firstPartyForCookies.protocolIsInHTTPFamily() && !firstPartyForCookies.host().isEmpty() ? firstPartyForCookies : url;
    if (top.host().isEmpty())
        return "--unknown--"_s;
    RegistrableDomain site { top };
    return site.isEmpty() ? top.host().convertToASCIILowercase() : site.string();
}

bool CurlNetworkSettingsHaiku::apply(CurlHandle& handle, const URL& url, const String& partition, Use use, bool withoutSecureDNS, const String& topSite) const
{
    // Caches: a third party's per top-level site, every non-default
    // session's apart from the profile's.
    if (!partition.isEmpty() || !m_isDefaultSession)
        handle.setPartitionShareHaiku(CurlPartitionShareHaiku::get(m_sessionKey, partition, use == Use::Request));
    handle.setPartitionHaiku(partition);
    handle.setHttp3ScopeHaiku(http3ScopeHaiku(partition));
    if (!partition.isEmpty() && CurlContext::singleton().isAltSvcEnabled()) {
        // libcurl's own Alt-Svc cache only in memory for a third party.
        curl_easy_setopt(handle.handle(), CURLOPT_ALTSVC, "");
    }

    switch (m_proxyMode) {
    case ProxyMode::System:
        break;
    case ProxyMode::None:
        handle.setNoProxyHaiku();
        break;
    case ProxyMode::Manual:
        if (auto proxy = proxyFor(url); !proxy.isEmpty()) {
            String user, password;
            {
                Locker locker { m_credentialLock };
                user = m_proxyUser;
                password = m_proxyPassword;
            }
            if (m_tor) {
                // A circuit per top-level site (#330).
                user = topSite.isEmpty() ? isolationSiteFor(url, { }) : topSite;
                password = makeString(m_torSecret, ':', m_torSites.get(user));
            }
            handle.setProxyHaiku(proxy, user, password);
            // A WebSocket goes through an HTTP proxy in a CONNECT tunnel.
            if (use == Use::Stream && (proxy.startsWith("http://"_s) || proxy.startsWith("https://"_s)))
                curl_easy_setopt(handle.handle(), CURLOPT_HTTPPROXYTUNNEL, 1L);
        } else
            handle.setNoProxyHaiku();
        break;
    }

    if (withoutSecureDNS || !usesSecureDNS(url))
        return false;
    curl_easy_setopt(handle.handle(), CURLOPT_DOH_URL, makeUTF8CString(m_dohURL).legacyCStringPointer());
    if (!m_dohBootstrap.isEmpty())
        handle.appendResolveHaiku(makeUTF8CString(m_dohBootstrap));
    return true;
}

curl_slist* CurlNetworkSettingsHaiku::applyToPlainHandle(CURL* handle, const URL& url, curl_slist*& headers, const URL& firstParty) const
{
    if (m_sendsGPC)
        headers = curl_slist_append(headers, "Sec-GPC: 1");
    switch (m_proxyMode) {
    case ProxyMode::System:
        break;
    case ProxyMode::None:
        curl_easy_setopt(handle, CURLOPT_PROXY, "");
        break;
    case ProxyMode::Manual:
        if (auto proxy = proxyFor(url); !proxy.isEmpty()) {
            // libcurl copies the strings it is given. No environment no_proxy.
            curl_easy_setopt(handle, CURLOPT_PROXY, makeUTF8CString(proxy).legacyCStringPointer());
            curl_easy_setopt(handle, CURLOPT_NOPROXY, "");
            if (m_tor) {
                auto site = isolationSiteFor(url, firstParty);
                curl_easy_setopt(handle, CURLOPT_PROXYUSERNAME, makeUTF8CString(site).legacyCStringPointer());
                curl_easy_setopt(handle, CURLOPT_PROXYPASSWORD, makeUTF8CString(makeString(m_torSecret, ':', m_torSites.get(site))).legacyCStringPointer());
                break;
            }
            Locker locker { m_credentialLock };
            if (!m_proxyUser.isEmpty()) {
                curl_easy_setopt(handle, CURLOPT_PROXYUSERNAME, makeUTF8CString(m_proxyUser).legacyCStringPointer());
                curl_easy_setopt(handle, CURLOPT_PROXYPASSWORD, makeUTF8CString(m_proxyPassword).legacyCStringPointer());
            }
        } else
            curl_easy_setopt(handle, CURLOPT_PROXY, "");
        break;
    }
    // Automatic mode falls back to the system's resolver (the same provider)
    // when DNS over HTTPS fails; these handles cannot retry, so they use the
    // system's from the start. A chosen provider is always used.
    if (m_dnsMode != DNSMode::Secure || !usesSecureDNS(url))
        return nullptr;
    curl_easy_setopt(handle, CURLOPT_DOH_URL, makeUTF8CString(m_dohURL).legacyCStringPointer());
    if (m_dohBootstrap.isEmpty())
        return nullptr;
    curl_slist* resolve = curl_slist_append(nullptr, makeUTF8CString(m_dohBootstrap).legacyCStringPointer());
    curl_easy_setopt(handle, CURLOPT_RESOLVE, resolve);
    return resolve;
}

Vector<CurlNetworkSettingsHaiku::ResolvedAddress> CurlNetworkSettingsHaiku::resolveHaiku(const String& host, uint16_t port) const
{
    Vector<ResolvedAddress> addresses;
    if (host.isEmpty() || isOnionHost(host))
        return addresses;
    auto bracketed = host.contains(':') && !host.startsWith('[') ? makeString('[', host, ']') : host;
    URL url { makeString("https://"_s, bracketed, ':', port, '/') };
    if (!usesSecureDNS(url)) {
        struct addrinfo hints { };
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_DGRAM;
        auto service = makeUTF8CString(String::number(port));
        struct addrinfo* resolved = nullptr;
        if (getaddrinfo(makeUTF8CString(host).legacyCStringPointer(), service.legacyCStringPointer(), &hints, &resolved) || !resolved)
            return addresses;
        for (auto* address = resolved; address; address = address->ai_next) {
            if (address->ai_addrlen > sizeof(sockaddr_storage))
                continue;
            sockaddr_storage storage { };
            memcpy(&storage, address->ai_addr, address->ai_addrlen);
            addresses.append({ storage, static_cast<socklen_t>(address->ai_addrlen) });
        }
        freeaddrinfo(resolved);
        return addresses;
    }
    // libcurl looks the name up over DNS over HTTPS, then asks for a socket
    // for each address: they are noted, and no socket is made.
    CURL* handle = curl_easy_init();
    if (!handle)
        return addresses;
    curl_slist* headers = nullptr;
    curl_slist* resolve = applyToPlainHandle(handle, url, headers);
    curl_easy_setopt(handle, CURLOPT_URL, makeUTF8CString(url.string()).legacyCStringPointer());
    curl_easy_setopt(handle, CURLOPT_PROXY, "");
    curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(handle, CURLOPT_CONNECT_ONLY, 1L);
    curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(handle, CURLOPT_OPENSOCKETDATA, &addresses);
    curl_easy_setopt(handle, CURLOPT_OPENSOCKETFUNCTION, +[](void* data, curlsocktype, struct curl_sockaddr* address) -> curl_socket_t {
        auto& addresses = *static_cast<Vector<ResolvedAddress>*>(data);
        if (address && address->addrlen <= sizeof(sockaddr_storage)) {
            sockaddr_storage storage { };
            memcpy(&storage, &address->addr, address->addrlen);
            if (!addresses.containsIf([&](auto& known) { return known.second == address->addrlen && !memcmp(&known.first, &storage, address->addrlen); }))
                addresses.append({ storage, static_cast<socklen_t>(address->addrlen) });
        }
        return CURL_SOCKET_BAD;
    });
    curl_easy_perform(handle);
    curl_easy_cleanup(handle);
    curl_slist_free_all(headers);
    curl_slist_free_all(resolve);
    return addresses;
}

static Lock s_processDefaultLock;
static RefPtr<CurlNetworkSettingsHaiku>& processDefault() WTF_REQUIRES_LOCK(s_processDefaultLock)
{
    static NeverDestroyed<RefPtr<CurlNetworkSettingsHaiku>> settings;
    return settings.get();
}

void CurlNetworkSettingsHaiku::setProcessDefaultHaiku(RefPtr<CurlNetworkSettingsHaiku>&& settings)
{
    Locker locker { s_processDefaultLock };
    processDefault() = WTF::move(settings);
}

RefPtr<CurlNetworkSettingsHaiku> CurlNetworkSettingsHaiku::processDefaultHaiku()
{
    Locker locker { s_processDefaultLock };
    return processDefault();
}

ResourceError CurlNetworkSettingsHaiku::secureDNSUnavailableError(const URL& url, const String& detail)
{
    return ResourceError("SummitSecureDNS"_s, CURLE_COULDNT_RESOLVE_HOST, url,
        makeString("Secure DNS is unavailable: "_s, detail.isEmpty() ? "the provider did not answer"_s : detail));
}

bool CurlNetworkSettingsHaiku::isSecureDNSUnavailableError(const ResourceError& error)
{
    return error.domain() == "SummitSecureDNS"_s;
}

// CurlPartitionShareHaiku ------------------------------------------------

namespace {
struct PartitionEntry {
    RefPtr<CurlPartitionShareHaiku> share;
    MonotonicTime usedAt;
};
}

static Lock s_partitionsLock;
static HashMap<String, PartitionEntry>& partitions() WTF_REQUIRES_LOCK(s_partitionsLock)
{
    static NeverDestroyed<HashMap<String, PartitionEntry>> map;
    return map;
}

static constexpr unsigned maximumPartitions = 48;
static constexpr Seconds idlePartitionLifetime = 10_min;

Ref<CurlPartitionShareHaiku> CurlPartitionShareHaiku::get(uint64_t sessionKey, const String& partition, bool sharesConnections)
{
    auto key = makeString(sessionKey, sharesConnections ? " r "_s : " s "_s, partition);
    auto now = MonotonicTime::now();
    Locker locker { s_partitionsLock };
    auto& map = partitions();
    auto found = map.find(key);
    if (found != map.end()) {
        found->value.usedAt = now;
        return *found->value.share;
    }
    // Partitions unused for a while are let go (handles still using one
    // keep it until they finish); then the least recently used beyond the
    // limit.
    map.removeIf([&](auto& entry) {
        return now - entry.value.usedAt > idlePartitionLifetime;
    });
    while (map.size() >= maximumPartitions) {
        auto oldest = map.begin();
        for (auto it = map.begin(); it != map.end(); ++it) {
            if (it->value.usedAt < oldest->value.usedAt)
                oldest = it;
        }
        map.remove(oldest);
    }
    Ref share = adoptRef(*new CurlPartitionShareHaiku(sharesConnections));
    map.add(key, PartitionEntry { share.copyRef(), now });
    return share;
}

void CurlPartitionShareHaiku::forgetSession(uint64_t sessionKey)
{
    auto prefix = makeString(sessionKey, ' ');
    Locker locker { s_partitionsLock };
    partitions().removeIf([&](auto& entry) {
        return entry.key.startsWith(prefix);
    });
}

CurlPartitionShareHaiku::CurlPartitionShareHaiku(bool sharesConnections)
{
    m_share = curl_share_init();
    curl_share_setopt(m_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
    curl_share_setopt(m_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
    if (sharesConnections)
        curl_share_setopt(m_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_CONNECT);
    curl_share_setopt(m_share, CURLSHOPT_LOCKFUNC, lock);
    curl_share_setopt(m_share, CURLSHOPT_UNLOCKFUNC, unlock);
    curl_share_setopt(m_share, CURLSHOPT_USERDATA, this);
}

CurlPartitionShareHaiku::~CurlPartitionShareHaiku()
{
    if (m_share)
        curl_share_cleanup(m_share);
}

void CurlPartitionShareHaiku::lock(CURL*, curl_lock_data data, curl_lock_access, void* userData)
{
    if (data >= 0 && data < CURL_LOCK_DATA_LAST)
        static_cast<CurlPartitionShareHaiku*>(userData)->m_locks[data].lock();
}

void CurlPartitionShareHaiku::unlock(CURL*, curl_lock_data data, void* userData)
{
    if (data >= 0 && data < CURL_LOCK_DATA_LAST)
        static_cast<CurlPartitionShareHaiku*>(userData)->m_locks[data].unlock();
}

} // namespace WebCore

#endif // PLATFORM(HAIKU) && USE(SUMMIT)
