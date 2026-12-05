/*
 * Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <optional>
#include <span>
#include <wtf/CompletionHandler.h>
#include <wtf/Function.h>
#include <wtf/KeyValuePair.h>
#include <wtf/Lock.h>
#include <wtf/ThreadSafeRefCounted.h>
#include <wtf/Vector.h>
#include <wtf/WeakPtr.h>
#include <wtf/Forward.h>
#include <wtf/text/CString.h>
#include <wtf/text/WTFString.h>

namespace WebCore {
class CurlNetworkSettingsHaiku;
}

namespace WebKit {

class NetworkTransportSession;
struct WebTransportQuicStateHaiku;

// Whether this build can do WebTransport (it was built with ngtcp2 and
// nghttp3) and SUMMIT_WEBTRANSPORT=0 does not turn it off.
bool webTransportAvailableHaiku();

// One WebTransport session over HTTP/3 (draft-ietf-webtrans-http3, as Safari
// and Chrome speak it): a QUIC connection of its own (ngtcp2, TLS from
// OpenSSL 3.5), HTTP/3 framing and an extended CONNECT (RFC 9220) whose
// stream is the session, WebTransport streams and HTTP datagrams (RFC 9297).
//
// QUIC runs on a thread of the connection's own; every call below may be made
// on the main thread, and every event reaches the NetworkTransportSession on
// the main thread. Stream IDs are QUIC stream IDs.
class WebTransportQuicConnectionHaiku final : public ThreadSafeRefCounted<WebTransportQuicConnectionHaiku> {
public:
    struct Configuration {
        UTF8CString host; // As DNS and TLS see it (IDNA, no brackets).
        uint16_t port { 443 };
        UTF8CString authority;
        UTF8CString path; // Path and query.
        Vector<std::pair<UTF8CString, UTF8CString>> headers; // Besides the pseudo-headers; lower-case names.
        Vector<Vector<uint8_t>> certificateHashes; // SHA-256 values of serverCertificateHashes.
        uint64_t maxIncomingBidirectionalStreams { 100 };
        uint64_t maxIncomingUnidirectionalStreams { 100 };
        // The session's: the host is looked up as its requests look names
        // up (DNS over HTTPS when they use it, #412).
        RefPtr<const WebCore::CurlNetworkSettingsHaiku> networkSettings;
    };

    static RefPtr<WebTransportQuicConnectionHaiku> create(Configuration&&);
    ~WebTransportQuicConnectionHaiku();

    void start(NetworkTransportSession&);
    void openStream(bool bidirectional, CompletionHandler<void(std::optional<int64_t>)>&&);
    void sendStreamData(int64_t streamID, Vector<uint8_t>&&, bool fin, CompletionHandler<void(bool)>&&);
    void sendDatagram(Vector<uint8_t>&&, CompletionHandler<void(bool)>&&);
    void resetStream(int64_t streamID, uint64_t webTransportErrorCode);
    void stopSending(int64_t streamID, uint64_t webTransportErrorCode);
    void closeSession(uint32_t code, UTF8CString&& reason);
    void exportKeyingMaterial(Vector<uint8_t>&& label, Vector<uint8_t>&& context, uint32_t length, CompletionHandler<void(std::optional<Vector<uint8_t>>&&)>&&);
    // Ends the connection at once (the session is going away).
    void shutdown();

    // HTTP/3 error codes of WebTransport stream errors (draft-ietf-webtrans-http3, 4.3).
    static uint64_t http3ErrorCode(uint64_t webTransportErrorCode);
    static std::optional<uint64_t> webTransportErrorCode(uint64_t http3ErrorCode);
    static constexpr uint64_t sessionGoneErrorCode = 0x170d7b68;

private:
    explicit WebTransportQuicConnectionHaiku(Configuration&&);

    friend struct WebTransportQuicStateHaiku;
    void post(Function<void(WebTransportQuicStateHaiku&)>&&);
    void runThread();
    void dispatchToSession(Function<void(NetworkTransportSession&)>&&);

    Configuration m_configuration;
    WeakPtr<NetworkTransportSession> m_session; // Main thread only.

    Lock m_commandsLock;
    Vector<Function<void(WebTransportQuicStateHaiku&)>> m_commands WTF_GUARDED_BY_LOCK(m_commandsLock);
    bool m_shutdownRequested WTF_GUARDED_BY_LOCK(m_commandsLock) { false };
    int m_wakeFds[2] { -1, -1 };
    bool m_started { false };
};

} // namespace WebKit
