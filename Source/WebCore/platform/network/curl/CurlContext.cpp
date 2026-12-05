/*
 * Copyright (C) 2013 Apple Inc. All rights reserved.
 * Copyright (C) 2018 Sony Interactive Entertainment Inc.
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
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. ``AS IS'' AND ANY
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
#include "CurlContext.h"

#if PLATFORM(HAIKU) && USE(SUMMIT)
#include "CurlNetworkSettingsHaiku.h"
#endif
#include <wtf/text/StringToIntegerConversion.h>

#include <cstdlib>
#include <cstring>
#if PLATFORM(HAIKU)
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <cstdio>
#include <sys/socket.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <wtf/Lock.h>
#endif

#if USE(CURL)
#include "CertificateInfo.h"
#include "CurlRequestScheduler.h"
#include "CurlSSLHandle.h"
#include "CurlSSLVerifier.h"
#include "CurlStreamScheduler.h"
#include "HTTPHeaderMap.h"
#include <NetworkLoadMetrics.h>
#include <mutex>
#include <wtf/FileSystem.h>
#include <wtf/MainThread.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/text/CString.h>
#include <wtf/text/MakeString.h>

#if OS(WINDOWS)
#include "WebCoreBundleWin.h"
#include <shlobj.h>
#include <shlwapi.h>
#endif

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(CurlMultiHandle);
WTF_MAKE_TZONE_ALLOCATED_IMPL(CurlHandle);

class EnvironmentVariableReader {
public:
    const char* read(const char* name) { return ::getenv(name); }
    bool defined(const char* name) { return read(name) != nullptr; }

    template<typename T> std::optional<T> readAs(const char* name)
    {
        if (const char* valueStr = read(name)) {
            T value;
            if (sscanf(valueStr, sscanTemplate<T>(), &value) == 1)
                return value;
        }

        return std::nullopt;
    }

private:
    template<typename T> const char* sscanTemplate()
    {
        ASSERT_NOT_REACHED();
        return nullptr;
    }
};

template<>
constexpr const char* EnvironmentVariableReader::sscanTemplate<signed>() { return "%d"; }

template<>
constexpr const char* EnvironmentVariableReader::sscanTemplate<unsigned>() { return "%u"; }

// ALPN Protocol ID (RFC7301) https://tools.ietf.org/html/rfc7301
static const ASCIILiteral httpVersion10 { "http/1.0"_s };
static const ASCIILiteral httpVersion11 { "http/1.1"_s };
static const ASCIILiteral httpVersion2 { "h2"_s };
static const ASCIILiteral httpVersion3 { "h3"_s };

// CurlContext -------------------------------------------------------------------

CurlContext& CurlContext::singleton()
{
    static NeverDestroyed<CurlContext> sharedInstance;
    return sharedInstance;
}

CurlContext::CurlContext()
{
    initShareHandle();

    EnvironmentVariableReader envVar;

    if (auto value = envVar.readAs<unsigned>("WEBKIT_CURL_DNS_CACHE_TIMEOUT"))
        m_dnsCacheTimeout = Seconds(*value);

    if (auto value = envVar.readAs<unsigned>("WEBKIT_CURL_CONNECT_TIMEOUT"))
        m_connectTimeout = Seconds(*value);

    long maxConnects { CurlDefaultMaxConnects };
    long maxTotalConnections { CurlDefaultMaxTotalConnections };
    long maxHostConnections { CurlDefaultMaxHostConnections };

    if (auto value = envVar.readAs<signed>("WEBKIT_CURL_MAXCONNECTS"))
        maxConnects = *value;

    if (auto value = envVar.readAs<signed>("WEBKIT_CURL_MAX_TOTAL_CONNECTIONS"))
        maxTotalConnections = *value;

    if (auto value = envVar.readAs<signed>("WEBKIT_CURL_MAX_HOST_CONNECTIONS"))
        maxHostConnections = *value;

    lazyInitialize(m_scheduler, makeUnique<CurlRequestScheduler>(maxConnects, maxTotalConnections, maxHostConnections));

    auto info = curl_version_info(CURLVERSION_NOW);
    RELEASE_ASSERT(info->features & CURL_VERSION_LARGEFILE);
    m_isAltSvcEnabled = info->features & CURL_VERSION_ALTSVC;
    m_isHttp2Enabled = info->features & CURL_VERSION_HTTP2;
    // HTTP/3 backend is supported in cURL since 8.5.0
#if LIBCURL_VERSION_NUM >= 0x080500
    m_isHttp3Enabled = (info->features & CURL_VERSION_HTTP3) && m_isAltSvcEnabled;
#endif

#ifndef NDEBUG
    m_verbose = envVar.defined("DEBUG_CURL");

    auto logFile = envVar.read("CURL_LOG_FILE");
    if (logFile)
        m_logFile = fopen(logFile, "a");
#endif
}

CurlContext::~CurlContext()
{
#ifndef NDEBUG
    if (m_logFile)
        fclose(m_logFile);
#endif
}

void CurlContext::initShareHandle()
{
    CURL* curl = curl_easy_init();

    if (!curl)
        return;

    curl_easy_setopt(curl, CURLOPT_SHARE, m_shareHandle.handle());

    curl_easy_cleanup(curl);
}

CurlStreamScheduler& CurlContext::streamScheduler()
{
    static NeverDestroyed<CurlStreamScheduler> sharedInstance;
    return sharedInstance;
}

void CurlContext::clearAlternativeServicesStorageFile()
{
    if (!m_alternativeServicesStorageFile.isEmpty())
        FileSystem::deleteFile(m_alternativeServicesStorageFile);
}

// CurlShareHandle --------------------------------------------

CurlShareHandle::CurlShareHandle()
{
    m_shareHandle = curl_share_init();
    curl_share_setopt(m_shareHandle, CURLSHOPT_SHARE, CURL_LOCK_DATA_COOKIE);
    curl_share_setopt(m_shareHandle, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
    curl_share_setopt(m_shareHandle, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
    curl_share_setopt(m_shareHandle, CURLSHOPT_LOCKFUNC, lockCallback);
    curl_share_setopt(m_shareHandle, CURLSHOPT_UNLOCKFUNC, unlockCallback);
}

CurlShareHandle::~CurlShareHandle()
{
    if (m_shareHandle)
        curl_share_cleanup(m_shareHandle);
}

void CurlShareHandle::lockCallback(CURL*, curl_lock_data data, curl_lock_access, void*)
{
    if (auto* mutex = mutexFor(data))
        mutex->lock();
}

void CurlShareHandle::unlockCallback(CURL*, curl_lock_data data, void*)
{
    if (auto* mutex = mutexFor(data))
        mutex->unlock();
}

Lock* CurlShareHandle::mutexFor(curl_lock_data data)
{
    static Lock cookieMutex;
    static Lock dnsMutex;
    static Lock shareMutex;
    static Lock sslSessionMutex;

    switch (data) {
    case CURL_LOCK_DATA_COOKIE:
        return &cookieMutex;
    case CURL_LOCK_DATA_DNS:
        return &dnsMutex;
    case CURL_LOCK_DATA_SHARE:
        return &shareMutex;
    case CURL_LOCK_DATA_SSL_SESSION:
        return &sslSessionMutex;
    default:
        ASSERT_NOT_REACHED();
        return nullptr;
    }
}

// CurlMultiHandle --------------------------------------------

CurlMultiHandle::CurlMultiHandle()
{
    m_multiHandle = curl_multi_init();
}

CurlMultiHandle::~CurlMultiHandle()
{
    if (m_multiHandle)
        curl_multi_cleanup(m_multiHandle);
}

void CurlMultiHandle::setMaxConnects(long maxConnects)
{
    if (maxConnects < 0)
        return;

    curl_multi_setopt(m_multiHandle, CURLMOPT_MAXCONNECTS, maxConnects);
}

void CurlMultiHandle::setMaxTotalConnections(long maxTotalConnections)
{
    curl_multi_setopt(m_multiHandle, CURLMOPT_MAX_TOTAL_CONNECTIONS, maxTotalConnections);
}

void CurlMultiHandle::setMaxHostConnections(long maxHostConnections)
{
    curl_multi_setopt(m_multiHandle, CURLMOPT_MAX_HOST_CONNECTIONS, maxHostConnections);
}

CURLMcode CurlMultiHandle::addHandle(CURL* handle)
{
    return curl_multi_add_handle(m_multiHandle, handle);
}

CURLMcode CurlMultiHandle::removeHandle(CURL* handle)
{
    return curl_multi_remove_handle(m_multiHandle, handle);
}

CURLMcode CurlMultiHandle::poll(const Vector<curl_waitfd>& extraFds, int timeoutMS)
{
    int numFds = 0;
    return curl_multi_poll(m_multiHandle, const_cast<curl_waitfd*>(extraFds.span().data()), extraFds.size(), timeoutMS, &numFds);
}

CURLMcode CurlMultiHandle::wakeUp()
{
    return curl_multi_wakeup(m_multiHandle);
}

CURLMcode CurlMultiHandle::perform(int& runningHandles)
{
    return curl_multi_perform(m_multiHandle, &runningHandles);
}

CURLMsg* CurlMultiHandle::readInfo(int& messagesInQueue)
{
    return curl_multi_info_read(m_multiHandle, &messagesInQueue);
}

#if PLATFORM(HAIKU)
// The connections' sockets, for closing those whose local address went away
// (NetworkStateNotifierHaiku.cpp): Haiku's TCP never fails them, and libcurl
// would keep sending requests on them. A connection closes its socket with
// the callback of the transfer that opened it, after that transfer may be
// gone: the callbacks take no data.
static Lock connectionSocketsLockHaiku;
static Vector<curl_socket_t>& connectionSocketsHaiku() WTF_REQUIRES_LOCK(connectionSocketsLockHaiku)
{
    static NeverDestroyed<Vector<curl_socket_t>> sockets;
    return sockets;
}

// Whether the OS's TCP sizes a connection's send queue itself (see openSocketHaiku()):
// air/OS from hrev60207+2648 (its revision counts the commits since hrev60207).
static bool osSizesSendQueueHaiku()
{
    struct utsname name;
    if (uname(&name))
        return false;
    unsigned base = 0;
    unsigned count = 0;
    if (sscanf(name.version, "hrev%u+%u", &base, &count) != 2)
        return false;
    return base > 60207 || (base == 60207 && count >= 2648);
}

static curl_socket_t openSocketHaiku(void*, curlsocktype purpose, struct curl_sockaddr* address)
{
    // As libcurl opens them, not inherited by programs started.
    curl_socket_t socket = ::socket(address->family, address->socktype, address->protocol);
    if (socket != CURL_SOCKET_BAD)
        fcntl(socket, F_SETFD, FD_CLOEXEC);
    // Haiku's TCP used to size only its receive buffer to the connection; the
    // send queue stayed at the 64 KB default, so no more than 64 KB was ever
    // in flight and an upload moved at most 64 KB per round trip, whatever
    // the link (#216). To Sydney (22 ms) from the X399: 2.7 MB/s; with 256 KB
    // 5.6-9.5 MB/s every time (larger queues were erratic then). air/OS's TCP
    // grows the send queue with the congestion window since hrev60207+2648
    // (haiku aa3cdec157, with the loss recovery fixes up to +2743), unless
    // the application sets SO_SNDBUF: there the size is left to it. 10 MB
    // fetch POSTs to Sydney on +2743: 9.5 MB/s with 256 KB, 25-31 MB/s
    // without. SUMMIT_TCP_SEND_BUFFER sets the size in bytes, 0 leaves the
    // OS's. libcurl adds SOCK_CLOEXEC to the type it passes.
    static const int sendBufferSize = [] {
        if (const char* value = getenv("SUMMIT_TCP_SEND_BUFFER"))
            return atoi(value);
        return osSizesSendQueueHaiku() ? 0 : 256 * 1024;
    }();
    if (socket != CURL_SOCKET_BAD && (address->socktype & ~(SOCK_CLOEXEC | SOCK_NONBLOCK)) == SOCK_STREAM && sendBufferSize > 0)
        setsockopt(socket, SOL_SOCKET, SO_SNDBUF, &sendBufferSize, sizeof(sendBufferSize));
    if (socket != CURL_SOCKET_BAD && purpose == CURLSOCKTYPE_IPCXN && (address->family == AF_INET || address->family == AF_INET6)) {
        Locker locker { connectionSocketsLockHaiku };
        connectionSocketsHaiku().append(socket);
    }
    return socket;
}

static int closeSocketHaiku(void*, curl_socket_t socket)
{
    {
        Locker locker { connectionSocketsLockHaiku };
        connectionSocketsHaiku().removeFirst(socket);
    }
    return ::close(socket);
}

static String socketAddressHaiku(const sockaddr_storage& address, int* port)
{
    char text[INET6_ADDRSTRLEN] = { };
    if (address.ss_family == AF_INET) {
        auto& inet = reinterpret_cast<const sockaddr_in&>(address);
        inet_ntop(AF_INET, &inet.sin_addr, text, sizeof(text));
        if (port)
            *port = ntohs(inet.sin_port);
    } else if (address.ss_family == AF_INET6) {
        auto& inet6 = reinterpret_cast<const sockaddr_in6&>(address);
        inet_ntop(AF_INET6, &inet6.sin6_addr, text, sizeof(text));
        if (port)
            *port = ntohs(inet6.sin6_port);
    }
    return String::fromLatin1(text);
}

// Ends the connections from the local address (and port, unless 0): each
// socket is replaced, under its descriptor, with one end of a socket pair
// whose other end is closed, which reads as ended at once. libcurl fails what
// was on them and leaves them out of its pool; its close callback then closes
// the replacement. Shutting the TCP socket down would not do: Haiku's TCP
// sends the FIN but goes on waiting for the peer's, which never comes from a
// dead connection. Returns how many there were.
static unsigned closeConnectionsHaiku(const Function<bool(const String&, int)>& matches)
{
    unsigned closed = 0;
    {
        Locker locker { connectionSocketsLockHaiku };
        for (auto socket : connectionSocketsHaiku()) {
            sockaddr_storage address { };
            socklen_t length = sizeof(address);
            if (getsockname(socket, reinterpret_cast<sockaddr*>(&address), &length))
                continue;
            int port = 0;
            if (!matches(socketAddressHaiku(address, &port), port))
                continue;
            int pair[2];
            if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair))
                continue;
            ::close(pair[1]);
            fcntl(pair[0], F_SETFL, fcntl(pair[0], F_GETFL) | O_NONBLOCK);
            if (dup2(pair[0], socket) == socket) {
                fcntl(socket, F_SETFD, FD_CLOEXEC);
                ++closed;
            }
            ::close(pair[0]);
        }
    }
    // A worker waiting in poll() for the old socket is not told.
    if (closed)
        CurlContext::singleton().scheduler().wakeUpHaiku();
    return closed;
}

void closeConnectionsFromHaiku(const Vector<String>& addresses)
{
    if (auto closed = closeConnectionsHaiku([&](const String& address, int) { return addresses.contains(address); }))
        fprintf(stderr, "Summit net: closed %u connection%s whose local address went away\n", closed, closed == 1 ? "" : "s");
}

bool closeConnectionFromHaiku(const String& address, int port)
{
    return port && closeConnectionsHaiku([&](const String& socketAddress, int socketPort) { return socketPort == port && socketAddress == address; });
}
#endif

// CurlHandle -------------------------------------------------

CurlHandle::CurlHandle()
{
    m_handle = curl_easy_init();
    curl_easy_setopt(m_handle, CURLOPT_ERRORBUFFER, m_errorBuffer);
    curl_easy_setopt(m_handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(m_handle, CURLOPT_COOKIEFILE, nullptr);
#if PLATFORM(HAIKU)
    curl_easy_setopt(m_handle, CURLOPT_OPENSOCKETFUNCTION, openSocketHaiku);
    curl_easy_setopt(m_handle, CURLOPT_CLOSESOCKETFUNCTION, closeSocketHaiku);
#endif

    enableShareHandle();
    enableAcceptEncoding();
    enableAllowedProtocols();
    enableAltSvc();

    setDnsCacheTimeout(CurlContext::singleton().dnsCacheTimeout());
    setConnectTimeout(CurlContext::singleton().connectTimeout());

    enableProxyIfExists();

#ifndef NDEBUG
    enableVerboseIfUsed();
    enableStdErrIfUsed();
#endif
}

CurlHandle::~CurlHandle()
{
    if (m_handle)
        curl_easy_cleanup(m_handle);
}

const String CurlHandle::errorDescription(CURLcode errorCode)
{
    return String::fromLatin1(curl_easy_strerror(errorCode));
}

void CurlHandle::enableSSL()
{
    auto& sslHandle = CurlContext::singleton().sslHandle();
    if (sslHandle.shouldIgnoreSSLErrors()) {
        setSslVerifyPeer(CurlHandle::VerifyPeer::Disable);
        setSslVerifyHost(CurlHandle::VerifyHost::LooseNameCheck);
    } else {
        setSslVerifyPeer(CurlHandle::VerifyPeer::Enable);
        setSslVerifyHost(CurlHandle::VerifyHost::StrictNameCheck);
    }

    setSslCipherList(sslHandle.cipherList().data());

    if (const auto& ecCurves = sslHandle.ecCurves(); !ecCurves.isNull())
        setSslECCurves(ecCurves.data());

    setSslCtxCallbackFunction(willSetupSslCtxCallback, this);

#if OS(WINDOWS)
    curl_easy_setopt(m_handle, CURLOPT_SSL_OPTIONS, CURLSSLOPT_NATIVE_CA);
#else
    if (auto* path = std::get_if<String>(&sslHandle.getCACertInfo()))
        setCACertPath(makeUTF8CString(*path));
    else if (auto data = std::get_if<CertificateInfo::Certificate>(&sslHandle.getCACertInfo()))
        setCACertBlob(const_cast<uint8_t*>(data->span().data()), data->size());
#endif
}

void CurlHandle::disableServerTrustEvaluation()
{
    setSslVerifyPeer(CurlHandle::VerifyPeer::Disable);
    setSslVerifyHost(CurlHandle::VerifyHost::LooseNameCheck);
}

#if USE(SUMMIT)
void CurlHandle::pinServerCertificateHaiku(const Vector<uint8_t>& leafSHA256)
{
    m_pinnedCertificateHaiku = leafSHA256;
    // The chain is still checked, and the verifier accepts only this leaf;
    // its names were shown to the user, so curl doesn't compare them.
    setSslVerifyPeer(CurlHandle::VerifyPeer::Enable);
    setSslVerifyHost(CurlHandle::VerifyHost::LooseNameCheck);
}
#endif

CURLcode CurlHandle::willSetupSslCtx(void* sslCtx)
{
    if (!sslCtx)
        return CURLE_ABORTED_BY_CALLBACK;

#if USE(SUMMIT)
    if (!m_sslVerifier && !m_pinnedCertificateHaiku.isEmpty())
        lazyInitialize(m_sslVerifier, makeUnique<CurlSSLVerifier>(sslCtx, m_pinnedCertificateHaiku));
#endif
    if (!m_sslVerifier)
        lazyInitialize(m_sslVerifier, makeUnique<CurlSSLVerifier>(sslCtx));

    return CURLE_OK;
}

CURLcode CurlHandle::willSetupSslCtxCallback(CURL*, void* sslCtx, void* userData)
{
    return static_cast<CurlHandle*>(userData)->willSetupSslCtx(sslCtx);
}

CURLcode CurlHandle::perform()
{
    return curl_easy_perform(m_handle);
}

CURLcode CurlHandle::pause(int bitmask)
{
    return curl_easy_pause(m_handle, bitmask);
}

void CurlHandle::enableShareHandle()
{
    curl_easy_setopt(m_handle, CURLOPT_SHARE, CurlContext::singleton().shareHandle().handle());
}

void CurlHandle::setURL(const URL& url, LocalhostAlias localhostAlias)
{
    m_url = url.isolatedCopy();

    URL curlUrl = url;

    // Remove any fragment part, otherwise curl will send it as part of the request.
    curlUrl.removeFragmentIdentifier();

    // Remove any query part sent to a local file.
    if (curlUrl.protocolIsFile()) {
        // By setting the query to a null string it'll be removed.
        if (!curlUrl.query().isEmpty())
            curlUrl.setQuery(String());
    }

    curl_easy_setopt(m_handle, CURLOPT_URL, makeUTF8CString(curlUrl.string()).legacyCStringPointer());

    if (url.protocolIs("https"_s))
        enableSSL();

    if (localhostAlias == LocalhostAlias::Enable) {
        auto host = url.host();
        auto port = url.port();
        if (!port)
            port = WTF::defaultPortForProtocol(url.protocol());

        if (port) {
            auto alias = makeString(host, ':', static_cast<unsigned>(*port), ":127.0.0.1"_s);

            m_localhostAlias.clear();
            m_localhostAlias.append(makeUTF8CString(alias));

            curl_easy_setopt(m_handle, CURLOPT_RESOLVE, m_localhostAlias.head());
        }
    }
}

void CurlHandle::appendRequestHeaders(const HTTPHeaderMap& headers)
{
    if (headers.size()) {
        for (auto& entry : headers)
            appendRequestHeader(entry.key, entry.value);
    }
}

void CurlHandle::appendRequestHeader(const String& name, const String& value)
{
    String header;

    if (value.isEmpty()) {
        // Insert the ; to tell curl that this header has an empty value.
        header = makeString(name, ';');
    } else {
        header = makeString(name, ": "_s, value);
    }

    appendRequestHeader(WTF::move(header));
}

void CurlHandle::removeRequestHeader(const String& name)
{
    // Add a header with no content, the internally used header will get disabled.
    auto header = makeString(name, ':');
    appendRequestHeader(WTF::move(header));
}

void CurlHandle::appendRequestHeader(const String& header)
{
    if (startsWithLettersIgnoringASCIICase(header, "proxy-"_s)) {
        bool needToEnable = m_proxyRequestHeaders.isEmpty();

        m_proxyRequestHeaders.append(makeUTF8CString(header));

        if (needToEnable)
            enableProxyRequestHeaders();
        return;
    }

    bool needToEnable = m_requestHeaders.isEmpty();

    m_requestHeaders.append(makeUTF8CString(header));

    if (needToEnable)
        enableRequestHeaders();
}

void CurlHandle::enableRequestHeaders()
{
    if (m_requestHeaders.isEmpty())
        return;

    const struct curl_slist* headers = m_requestHeaders.head();
    curl_easy_setopt(m_handle, CURLOPT_HTTPHEADER, headers);
}

void CurlHandle::enableProxyRequestHeaders()
{
    if (m_proxyRequestHeaders.isEmpty())
        return;

    const struct curl_slist* headers = m_proxyRequestHeaders.head();
    curl_easy_setopt(m_handle, CURLOPT_PROXYHEADER, headers);
}

#if PLATFORM(HAIKU)
// libcurl keeps Alt-Svc in a file each transfer reads when it starts and
// writes when it ends, so of transfers that overlap the last one to end wins
// and the others' entries are lost: a page's own origin rarely kept its h3
// entry, and HTTP/3 was hardly ever used. The network process remembers the
// origins itself, from the responses' Alt-Svc headers (an h3 alternative on
// the same port, for its max age, 24 hours by default; "clear" forgets),
// and asks libcurl for HTTP/3 for them, which falls back to TCP when QUIC
// does not get through. SUMMIT_HTTP3=0 leaves it to libcurl's own cache.
static bool usesHttp3OriginsHaiku()
{
    static const bool enabled = [] {
        const char* value = getenv("SUMMIT_HTTP3");
        return !value || strcmp(value, "0");
    }();
    return enabled;
}

static String http3OriginKeyHaiku(const URL& url, const String& partition = { })
{
    if (!partition.isEmpty())
        return makeString(partition, ' ', url.host(), ':', url.port().value_or(443));
    return makeString(url.host(), ':', url.port().value_or(443));
}

void CurlContext::noteAlternativeServiceHaiku(const URL& url, StringView value, const String& partition)
{
    if (!m_isHttp3Enabled || !usesHttp3OriginsHaiku() || !url.protocolIs("https"_s))
        return;
    auto key = http3OriginKeyHaiku(url, partition);
    if (value.trim(isASCIIWhitespace<char16_t>) == "clear"_s) {
        Locker locker { m_http3OriginsLock };
        m_http3OriginsHaiku.remove(key);
        return;
    }
    const auto samePort = makeString("h3=\":"_s, url.port().value_or(443), '"');
    for (auto alternative : value.split(',')) {
        alternative = alternative.trim(isASCIIWhitespace<char16_t>);
        if (!alternative.startsWith(StringView(samePort)))
            continue;
        Seconds maxAge = 24_h;
        for (auto parameter : alternative.split(';')) {
            parameter = parameter.trim(isASCIIWhitespace<char16_t>);
            if (parameter.startsWith("ma="_s)) {
                if (auto seconds = parseInteger<uint64_t>(parameter.substring(3)))
                    maxAge = Seconds(std::min<uint64_t>(*seconds, 30 * 24 * 3600));
            }
        }
        Locker locker { m_http3OriginsLock };
        if (maxAge)
            m_http3OriginsHaiku.set(key, MonotonicTime::now() + maxAge);
        else
            m_http3OriginsHaiku.remove(key);
        return;
    }
}

#if USE(SUMMIT)
void CurlContext::forgetHttp3OriginsHaiku(uint64_t sessionKey)
{
    auto prefix = makeString(sessionKey, ' ');
    Locker locker { m_http3OriginsLock };
    m_http3OriginsHaiku.removeIf([&](auto& entry) { return entry.key.startsWith(prefix); });
}
#endif

bool CurlContext::prefersHttp3Haiku(const URL& url, const String& partition)
{
    if (!m_isHttp3Enabled || !usesHttp3OriginsHaiku() || !url.protocolIs("https"_s))
        return false;
    Locker locker { m_http3OriginsLock };
    auto found = m_http3OriginsHaiku.find(http3OriginKeyHaiku(url, partition));
    if (found == m_http3OriginsHaiku.end())
        return false;
    if (found->value < MonotonicTime::now()) {
        m_http3OriginsHaiku.remove(found);
        return false;
    }
    return true;
}
#endif

void CurlHandle::enableHttp()
{
    auto isHttp2Enabled = CurlContext::singleton().isHttp2Enabled();
    auto isHttp3Enabled = CurlContext::singleton().isHttp3Enabled();

#if PLATFORM(HAIKU)
#if USE(SUMMIT)
    // Through a proxy, QUIC would go around it (#329): TCP only.
    if (!m_usesProxyHaiku && CurlContext::singleton().prefersHttp3Haiku(m_url, m_http3ScopeHaiku)) {
#else
    if (CurlContext::singleton().prefersHttp3Haiku(m_url)) {
#endif
        // HTTP/3 first, TCP (h2 or HTTP/1.1) if QUIC fails.
        curl_easy_setopt(m_handle, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_3);
        curl_easy_setopt(m_handle, CURLOPT_PIPEWAIT, 0L);
        return;
    }
#endif
    if (m_url.protocolIs("https"_s) && (isHttp2Enabled || isHttp3Enabled)) {
        // The appropriate HTTP version is selected based on ALPN, Alt-Svc, etc.
        curl_easy_setopt(m_handle, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_NONE);
#if PLATFORM(HAIKU)
        // PIPEWAIT can strand sibling requests behind a streaming response
        // when a pending TLS connection falls back to HTTP/1.1 without ALPN.
        // Use curl's default connection policy. Established HTTP/2 connections
        // still multiplex, and the scheduler's per-host connection limit holds.
        curl_easy_setopt(m_handle, CURLOPT_PIPEWAIT, 0L);
#else
        curl_easy_setopt(m_handle, CURLOPT_PIPEWAIT, 1L);
#endif
#if LIBCURL_VERSION_NUM <= 0x075500
        curl_easy_setopt(m_handle, CURLOPT_SSL_ENABLE_ALPN, 1L);
        curl_easy_setopt(m_handle, CURLOPT_SSL_ENABLE_NPN, 0L);
#endif
    } else
        curl_easy_setopt(m_handle, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
}

void CurlHandle::enableHttpGetRequest()
{
    enableHttp();
    curl_easy_setopt(m_handle, CURLOPT_HTTPGET, 1L);
}

void CurlHandle::enableHttpHeadRequest()
{
    enableHttp();
    curl_easy_setopt(m_handle, CURLOPT_NOBODY, 1L);
}

void CurlHandle::enableHttpPostRequest(curl_off_t size)
{
    enableHttp();
    curl_easy_setopt(m_handle, CURLOPT_POST, 1L);
    curl_easy_setopt(m_handle, CURLOPT_POSTFIELDSIZE_LARGE, size);
}

void CurlHandle::enableHttpPutRequest(curl_off_t size)
{
    enableHttp();
    curl_easy_setopt(m_handle, CURLOPT_UPLOAD, 1L);
    curl_easy_setopt(m_handle, CURLOPT_INFILESIZE_LARGE, size);
}

void CurlHandle::setHttpCustomRequest(const String& method)
{
    enableHttp();
    curl_easy_setopt(m_handle, CURLOPT_CUSTOMREQUEST, makeLossyASCIICString(method).data());
}

void CurlHandle::enableAcceptEncoding()
{
    // enable all supported built-in compressions (gzip and deflate) through Accept-Encoding:
    curl_easy_setopt(m_handle, CURLOPT_ACCEPT_ENCODING, "");
}

void CurlHandle::enableAllowedProtocols()
{
    curl_easy_setopt(m_handle, CURLOPT_PROTOCOLS_STR, "file,http,https");
}

void CurlHandle::enableAltSvc()
{
    if (!CurlContext::singleton().isAltSvcEnabled())
        return;

    if (CurlContext::singleton().alternativeServicesStorageFile().isEmpty())
        return;

#if OS(HAIKU)
    // CURLOPT_ALTSVC makes libcurl read the cache file when the option is set
    // and write it back when the handle is cleaned up: two file operations on
    // BFS for every request, on the transfer thread, which is what kept new
    // requests waiting behind a queue of set-up tasks (10-15 ms each). The
    // cache only pays off for HTTP/3 discovery (h2 comes from ALPN), and the
    // network process keeps its own HTTP/3 origins (usesHttp3OriginsHaiku()),
    // so the file is used only when HTTP/3 is left to libcurl
    // (SUMMIT_HTTP3=0) or SUMMIT_CURL_ALTSVC=1 asks for it. (It came back on
    // every request when the air/OS libcurl gained HTTP/3, #205.)
    static const bool wanted = [] {
        const char* value = getenv("SUMMIT_CURL_ALTSVC");
        return value && !strcmp(value, "1");
    }();
    bool libcurlDiscoversHttp3 = CurlContext::singleton().isHttp3Enabled() && !usesHttp3OriginsHaiku();
    if (!libcurlDiscoversHttp3 && !wanted)
        return;
#endif

    long altSvcCtrl = CURLALTSVC_H1;
    altSvcCtrl |= CurlContext::singleton().isHttp2Enabled() ? CURLALTSVC_H2 : 0;
    altSvcCtrl |= CurlContext::singleton().isHttp3Enabled() ? CURLALTSVC_H3 : 0;

    curl_easy_setopt(m_handle, CURLOPT_ALTSVC, makeUTF8CString(CurlContext::singleton().alternativeServicesStorageFile()).legacyCStringPointer());
    curl_easy_setopt(m_handle, CURLOPT_ALTSVC_CTRL, altSvcCtrl);
}

void CurlHandle::setHttpAuthUserPass(const String& user, const String& password, long authType)
{
    curl_easy_setopt(m_handle, CURLOPT_USERNAME, makeUTF8CString(user).legacyCStringPointer());
    curl_easy_setopt(m_handle, CURLOPT_PASSWORD, makeUTF8CString(password).legacyCStringPointer());
    curl_easy_setopt(m_handle, CURLOPT_HTTPAUTH, authType);
}

void CurlHandle::setCACertPath(UTF8CStringView path)
{
    if (!path.isNull())
        curl_easy_setopt(m_handle, CURLOPT_CAINFO, path.utf8());
}

void CurlHandle::setCACertBlob(void* data, size_t length)
{
    if (!data || !length)
        return;

    curl_blob blob;
    blob.data = data;
    blob.len = length;
    blob.flags = CURL_BLOB_NOCOPY;

    curl_easy_setopt(m_handle, CURLOPT_CAINFO_BLOB, &blob);
}

void CurlHandle::setSslVerifyPeer(VerifyPeer verifyPeer)
{
    curl_easy_setopt(m_handle, CURLOPT_SSL_VERIFYPEER, static_cast<long>(verifyPeer));
}

void CurlHandle::setSslVerifyHost(VerifyHost verifyHost)
{
    curl_easy_setopt(m_handle, CURLOPT_SSL_VERIFYHOST, static_cast<long>(verifyHost));
}

void CurlHandle::setSslCipherList(const char* cipherList)
{
    curl_easy_setopt(m_handle, CURLOPT_SSL_CIPHER_LIST, cipherList);
}

void CurlHandle::setSslECCurves(const char* ecCurves)
{
    curl_easy_setopt(m_handle, CURLOPT_SSL_EC_CURVES, ecCurves);
}

void CurlHandle::enableProxyIfExists()
{
    auto& proxy = CurlContext::singleton().proxySettings();

    switch (proxy.mode()) {
    case CurlProxySettings::Mode::Default :
        // For the proxy set by environment variable
        if (!proxy.user().isEmpty())
            curl_easy_setopt(m_handle, CURLOPT_PROXYUSERNAME, makeUTF8CString(proxy.user()).legacyCStringPointer());
        if (!proxy.password().isEmpty())
            curl_easy_setopt(m_handle, CURLOPT_PROXYPASSWORD, makeUTF8CString(proxy.password()).legacyCStringPointer());
        curl_easy_setopt(m_handle, CURLOPT_PROXYAUTH, proxy.authMethod());
        break;
    case CurlProxySettings::Mode::NoProxy :
        // Disable the use of a proxy, even if there is an environment variable set for it.
        curl_easy_setopt(m_handle, CURLOPT_PROXY, "");
        break;
    case CurlProxySettings::Mode::Custom :
        curl_easy_setopt(m_handle, CURLOPT_PROXY, makeUTF8CString(proxy.url()).legacyCStringPointer());
        curl_easy_setopt(m_handle, CURLOPT_NOPROXY, makeUTF8CString(proxy.ignoreHosts()).legacyCStringPointer());
        curl_easy_setopt(m_handle, CURLOPT_PROXYAUTH, proxy.authMethod());
        break;
    }
}

static CURLoption safeTimeValue(double time)
{
    auto value = static_cast<unsigned>(time >= 0.0 ? time : 0);
    return static_cast<CURLoption>(value);
}

#if PLATFORM(HAIKU) && USE(SUMMIT)
void CurlHandle::setPartitionShareHaiku(Ref<CurlPartitionShareHaiku>&& share)
{
    curl_easy_setopt(m_handle, CURLOPT_SHARE, share->handle());
    m_partitionShareHaiku = WTF::move(share);
}

void CurlHandle::setProxyHaiku(const String& proxyURL, const String& user, const String& password)
{
    curl_easy_setopt(m_handle, CURLOPT_PROXY, makeUTF8CString(proxyURL).legacyCStringPointer());
    // Not NULL: libcurl would then go around the proxy for the hosts in the
    // environment's no_proxy. The session's own exceptions are in proxyFor().
    curl_easy_setopt(m_handle, CURLOPT_NOPROXY, "");
    if (!user.isEmpty() || !password.isEmpty()) {
        curl_easy_setopt(m_handle, CURLOPT_PROXYUSERNAME, makeUTF8CString(user).legacyCStringPointer());
        curl_easy_setopt(m_handle, CURLOPT_PROXYPASSWORD, makeUTF8CString(password).legacyCStringPointer());
    }
    curl_easy_setopt(m_handle, CURLOPT_PROXYAUTH, static_cast<long>(kCURLAUTH_ANY));
    // A proxy reached over TLS (#333) is checked against the sites' CAs.
    if (proxyURL.startsWith("https://"_s)) {
        const auto& caInfo = CurlContext::singleton().sslHandle().getCACertInfo();
        if (auto* path = std::get_if<String>(&caInfo))
            curl_easy_setopt(m_handle, CURLOPT_PROXY_CAINFO, makeUTF8CString(*path).data());
        else if (auto* data = std::get_if<CertificateInfo::Certificate>(&caInfo)) {
            curl_blob blob { const_cast<uint8_t*>(data->span().data()), data->size(), CURL_BLOB_COPY };
            curl_easy_setopt(m_handle, CURLOPT_PROXY_CAINFO_BLOB, &blob);
        }
    }
    m_proxyURLHaiku = proxyURL;
    m_usesProxyHaiku = true;
}

void CurlHandle::setNoProxyHaiku()
{
    // An empty proxy: none, whatever the environment says.
    curl_easy_setopt(m_handle, CURLOPT_PROXY, "");
    m_proxyURLHaiku = { };
    m_usesProxyHaiku = false;
}

void CurlHandle::appendResolveHaiku(UTF8CStringView entry)
{
    m_localhostAlias.append(entry);
    curl_easy_setopt(m_handle, CURLOPT_RESOLVE, m_localhostAlias.head());
}
#endif

void CurlHandle::setDnsCacheTimeout(Seconds timeout)
{
    curl_easy_setopt(m_handle, CURLOPT_DNS_CACHE_TIMEOUT, safeTimeValue(timeout.seconds()));
}

void CurlHandle::setConnectTimeout(Seconds timeout)
{
    curl_easy_setopt(m_handle, CURLOPT_CONNECTTIMEOUT, safeTimeValue(timeout.seconds()));
}

void CurlHandle::setTimeout(Seconds timeout)
{
    // Originally CURLOPT_TIMEOUT_MS was used here, but that is not the
    // idle timeout, but entire duration time limit. It's not safe to specify
    // such a time limit for communications, such as downloading.
    // CURLOPT_LOW_SPEED_LIMIT is used instead. It enables the speed watcher
    // and if the speed is below specified limit and last for specified duration,
    // it invokes timeout error.
    curl_easy_setopt(m_handle, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(m_handle, CURLOPT_LOW_SPEED_TIME, safeTimeValue(timeout.seconds()));
}

void CurlHandle::setHeaderCallbackFunction(curl_write_callback callbackFunc, void* userData)
{
    curl_easy_setopt(m_handle, CURLOPT_HEADERFUNCTION, callbackFunc);
    curl_easy_setopt(m_handle, CURLOPT_HEADERDATA, userData);
}

void CurlHandle::setWriteCallbackFunction(curl_write_callback callbackFunc, void* userData)
{
    curl_easy_setopt(m_handle, CURLOPT_WRITEFUNCTION, callbackFunc);
    curl_easy_setopt(m_handle, CURLOPT_WRITEDATA, userData);
}

void CurlHandle::setReadCallbackFunction(curl_read_callback callbackFunc, void* userData)
{
    curl_easy_setopt(m_handle, CURLOPT_READFUNCTION, callbackFunc);
    curl_easy_setopt(m_handle, CURLOPT_READDATA, userData);
}

void CurlHandle::setSeekCallbackFunction(curl_seek_callback callbackFunc, void* userData)
{
    curl_easy_setopt(m_handle, CURLOPT_SEEKFUNCTION, callbackFunc);
    curl_easy_setopt(m_handle, CURLOPT_SEEKDATA, userData);
}

void CurlHandle::setSslCtxCallbackFunction(curl_ssl_ctx_callback callbackFunc, void* userData)
{
    curl_easy_setopt(m_handle, CURLOPT_SSL_CTX_DATA, userData);
    curl_easy_setopt(m_handle, CURLOPT_SSL_CTX_FUNCTION, callbackFunc);
}

void CurlHandle::setDebugCallbackFunction(curl_debug_callback callbackFunc, void* userData)
{
    curl_easy_setopt(m_handle, CURLOPT_DEBUGFUNCTION, callbackFunc);
    curl_easy_setopt(m_handle, CURLOPT_DEBUGDATA, userData);
    curl_easy_setopt(m_handle, CURLOPT_VERBOSE, 1L);
}

void CurlHandle::enableConnectionOnly()
{
    curl_easy_setopt(m_handle, CURLOPT_CONNECT_ONLY, 1L);
    curl_easy_setopt(m_handle, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
}

std::optional<String> CurlHandle::getProxyUrl()
{
#if PLATFORM(HAIKU) && USE(SUMMIT)
    if (m_usesProxyHaiku)
        return m_proxyURLHaiku;
#endif
    auto& proxy = CurlContext::singleton().proxySettings();
    if (proxy.mode() == CurlProxySettings::Mode::Default)
        return std::nullopt;

    return proxy.url();
}

std::optional<long> CurlHandle::getResponseCode()
{
    if (!m_handle)
        return std::nullopt;

    long responseCode;
    CURLcode errorCode = curl_easy_getinfo(m_handle, CURLINFO_RESPONSE_CODE, &responseCode);
    if (errorCode != CURLE_OK)
        return std::nullopt;

    return responseCode;
}

std::optional<long> CurlHandle::getHttpConnectCode()
{
    if (!m_handle)
        return std::nullopt;

    long httpConnectCode;
    CURLcode errorCode = curl_easy_getinfo(m_handle, CURLINFO_HTTP_CONNECTCODE, &httpConnectCode);
    if (errorCode != CURLE_OK)
        return std::nullopt;

    return httpConnectCode;
}

std::optional<long> CurlHandle::getHttpAuthAvail()
{
    auto allowedAuthMethods = CURLAUTH_DIGEST | CURLAUTH_BASIC;

    if (!m_handle)
        return std::nullopt;

    long httpAuthAvailable;
    CURLcode errorCode = curl_easy_getinfo(m_handle, CURLINFO_HTTPAUTH_AVAIL, &httpAuthAvailable);
    if (errorCode != CURLE_OK)
        return std::nullopt;

    return httpAuthAvailable & allowedAuthMethods;
}

std::optional<long> CurlHandle::getProxyAuthAvail()
{
    auto allowedAuthMethods = CURLAUTH_DIGEST | CURLAUTH_BASIC;

    if (!m_handle)
        return std::nullopt;

    long proxyAuthAvailable;
    CURLcode errorCode = curl_easy_getinfo(m_handle, CURLINFO_PROXYAUTH_AVAIL, &proxyAuthAvailable);
    if (errorCode != CURLE_OK)
        return std::nullopt;

    return proxyAuthAvailable & allowedAuthMethods;
}

std::optional<long> CurlHandle::getHttpVersion()
{
    if (!m_handle)
        return std::nullopt;

    long version;
    CURLcode errorCode = curl_easy_getinfo(m_handle, CURLINFO_HTTP_VERSION, &version);
    if (errorCode != CURLE_OK)
        return std::nullopt;

    return version;
}

std::optional<long> CurlHandle::getSSLVerifyResult() const
{
    if (!m_handle)
        return std::nullopt;

    long verifyResult;
    auto errorCode = curl_easy_getinfo(m_handle, CURLINFO_SSL_VERIFYRESULT, &verifyResult);
    if (errorCode != CURLE_OK)
        return std::nullopt;

    return verifyResult;
}

std::optional<SSL*> CurlHandle::sslConnection() const
{
    curl_tlssessioninfo* info = nullptr;

    auto errorCode = curl_easy_getinfo(m_handle, CURLINFO_TLS_SSL_PTR, &info);
    if (errorCode != CURLE_OK)
        return std::nullopt;

    if (!info || info->backend != CURLSSLBACKEND_OPENSSL || !info->internals)
        return std::nullopt;

    return static_cast<SSL*>(info->internals);
}

std::optional<NetworkLoadMetrics> CurlHandle::getNetworkLoadMetrics(MonotonicTime startTime)
{
    double nameLookup = 0.0;
    double connect = 0.0;
    double appConnect = 0.0;
    double startTransfer = 0.0;
    long version = 0;
    curl_off_t responseBodySize = 0;

    if (!m_handle)
        return std::nullopt;

    CURLcode errorCode = curl_easy_getinfo(m_handle, CURLINFO_NAMELOOKUP_TIME, &nameLookup);
    if (errorCode != CURLE_OK)
        return std::nullopt;

    errorCode = curl_easy_getinfo(m_handle, CURLINFO_CONNECT_TIME, &connect);
    if (errorCode != CURLE_OK)
        return std::nullopt;

    errorCode = curl_easy_getinfo(m_handle, CURLINFO_APPCONNECT_TIME, &appConnect);
    if (errorCode != CURLE_OK)
        return std::nullopt;

    errorCode = curl_easy_getinfo(m_handle, CURLINFO_STARTTRANSFER_TIME, &startTransfer);
    if (errorCode != CURLE_OK)
        return std::nullopt;

    errorCode = curl_easy_getinfo(m_handle, CURLINFO_HTTP_VERSION, &version);
    if (errorCode != CURLE_OK)
        return std::nullopt;

    errorCode = curl_easy_getinfo(m_handle, CURLINFO_SIZE_DOWNLOAD_T, &responseBodySize);
    if (errorCode != CURLE_OK)
        return std::nullopt;

    NetworkLoadMetrics networkLoadMetrics;

    networkLoadMetrics.fetchStart = startTime;
    networkLoadMetrics.domainLookupStart = startTime;
    networkLoadMetrics.domainLookupEnd = startTime + Seconds(nameLookup);
    networkLoadMetrics.connectStart = networkLoadMetrics.domainLookupEnd;
    networkLoadMetrics.connectEnd = startTime + Seconds(connect);

    if (appConnect > 0.0) {
        networkLoadMetrics.secureConnectionStart = networkLoadMetrics.connectEnd;
        networkLoadMetrics.connectEnd = startTime + Seconds(appConnect);
    }

    networkLoadMetrics.requestStart = networkLoadMetrics.connectEnd;
    networkLoadMetrics.responseStart = startTime + Seconds(startTransfer);

    if (version == CURL_HTTP_VERSION_1_0)
        networkLoadMetrics.protocol = httpVersion10;
    else if (version == CURL_HTTP_VERSION_1_1)
        networkLoadMetrics.protocol = httpVersion11;
    else if (version == CURL_HTTP_VERSION_2)
        networkLoadMetrics.protocol = httpVersion2;
    else if (version == CURL_HTTP_VERSION_3)
        networkLoadMetrics.protocol = httpVersion3;

    networkLoadMetrics.responseBodyBytesReceived = responseBodySize;

    return networkLoadMetrics;
}

void CurlHandle::addExtraNetworkLoadMetrics(NetworkLoadMetrics& networkLoadMetrics)
{
    curl_off_t requestBodySize = 0;
    long responseHeaderSize = 0;
    char* ip = nullptr;
    long port = 0;

    CURLcode errorCode = curl_easy_getinfo(m_handle, CURLINFO_SIZE_UPLOAD_T, &requestBodySize);
    if (errorCode != CURLE_OK)
        return;

    errorCode = curl_easy_getinfo(m_handle, CURLINFO_HEADER_SIZE, &responseHeaderSize);
    if (errorCode != CURLE_OK)
        return;

    errorCode = curl_easy_getinfo(m_handle, CURLINFO_PRIMARY_IP, &ip);
    if (errorCode != CURLE_OK)
        return;

    errorCode = curl_easy_getinfo(m_handle, CURLINFO_PRIMARY_PORT, &port);
    if (errorCode != CURLE_OK)
        return;

    auto additionalMetrics = AdditionalNetworkLoadMetricsForWebInspector::create();
    if (!m_tlsConnectionInfo) {
        if (auto ssl = sslConnection()) {
            lazyInitialize(m_tlsConnectionInfo, makeUnique<TLSConnectionInfo>());
            m_tlsConnectionInfo->protocol = OpenSSL::tlsVersion(*ssl);
            m_tlsConnectionInfo->cipher = OpenSSL::tlsCipherName(*ssl);
        }
    }

    additionalMetrics->requestBodyBytesSent = requestBodySize;
    additionalMetrics->responseHeaderBytesReceived = responseHeaderSize;

    if (ip)
        additionalMetrics->remoteAddress = port ? makeString(unsafeSpan(ip), ':', port) : String::fromLatin1(ip);

    if (m_tlsConnectionInfo) {
        additionalMetrics->tlsProtocol = m_tlsConnectionInfo->protocol;
        additionalMetrics->tlsCipher = m_tlsConnectionInfo->cipher;
    }

    networkLoadMetrics.additionalNetworkLoadMetricsForWebInspector = WTF::move(additionalMetrics);
}

std::optional<CertificateInfo> CurlHandle::certificateInfo() const
{
    if (m_certificateInfo)
        return *m_certificateInfo;

    if (m_sslVerifier) {
        if (auto certificateInfo = m_sslVerifier->createCertificateInfo(getSSLVerifyResult())) {
            m_certificateInfo = WTF::move(certificateInfo);
            return *m_certificateInfo;
        }
    }

    // If you use an existing HTTP/2 connection, SSLVerifier does not exist.
    if (auto ssl = sslConnection()) {
        if (auto certificateInfo = OpenSSL::createCertificateInfo(getSSLVerifyResult(), *ssl)) {
            m_certificateInfo = WTF::move(certificateInfo);
            return *m_certificateInfo;
        }
    }

    return std::nullopt;
}

#ifndef NDEBUG

void CurlHandle::enableVerboseIfUsed()
{
    if (CurlContext::singleton().isVerbose())
        curl_easy_setopt(m_handle, CURLOPT_VERBOSE, 1);
}

void CurlHandle::enableStdErrIfUsed()
{
    if (auto log = CurlContext::singleton().getLogFile())
        curl_easy_setopt(m_handle, CURLOPT_STDERR, log);
}

#endif

std::expected<curl_socket_t, CURLcode> CurlHandle::getActiveSocket()
{
    curl_socket_t socket;

    CURLcode errorCode = curl_easy_getinfo(m_handle, CURLINFO_ACTIVESOCKET, &socket);
    if (errorCode != CURLE_OK)
        return makeUnexpected(errorCode);

    return socket;
}

CURLcode CurlHandle::send(const uint8_t* buffer, size_t bufferSize, size_t& bytesSent)
{
    return curl_easy_send(m_handle, buffer, bufferSize, &bytesSent);
}

CURLcode CurlHandle::receive(uint8_t* buffer, size_t bufferSize, size_t& bytesRead)
{
    return curl_easy_recv(m_handle, buffer, bufferSize, &bytesRead);
}

}

#endif
