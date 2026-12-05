/*
 * Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#include "config.h"
#include "NetworkTransportSession.h"

#include "AuthenticationChallengeDisposition.h"
#include "AuthenticationManager.h"
#include "MessageSenderInlines.h"
#include "NetworkConnectionToWebProcess.h"
#include "NetworkProcess.h"
#include "NetworkTransportStream.h"
#include "WebTransportQuicConnectionHaiku.h"
#include "WebTransportSessionMessages.h"
#include <WebCore/AuthenticationChallenge.h>
#include <WebCore/CertificateInfo.h>
#include <WebCore/ClientOrigin.h>
#include <WebCore/Credential.h>
#include <WebCore/CurlNetworkSettingsHaiku.h>
#include <WebCore/Exception.h>
#include <WebCore/ExceptionCode.h>
#include <WebCore/HTTPParsers.h>
#include <WebCore/RFC8941.h>
#include <WebCore/ResourceError.h>
#include <WebCore/WebTransportConnectionInfo.h>
#if PLATFORM(HAIKU)
#include <curl/curl.h>
#else
#include "NetworkSessionSoup.h"
#include <WebCore/SoupNetworkSession.h>
#endif

namespace WebKit {

// The QUIC side only reports what the server sent; what a session may
// expose and in which order is decided here, as NetworkTransportSessionCocoa
// does with Network.framework.

RefPtr<NetworkTransportSession> NetworkTransportSession::create(NetworkConnectionToWebProcess& connectionToWebProcess, WebTransportSessionIdentifier identifier, URL&& url, WebCore::WebTransportOptions&& options, Vector<KeyValuePair<String, String>>&& additionalHeaders, WebKit::WebPageProxyIdentifier&& pageID, WebCore::ClientOrigin&& clientOrigin)
{
    if (!url.protocolIs("https"_s) || url.host().isEmpty())
        return nullptr;

    WebTransportQuicConnectionHaiku::Configuration configuration;
#if USE(SUMMIT)
    // QUIC goes straight to the server over UDP: never for a Tor session or
    // one whose proxy the address would use (the page would learn the real
    // address), nor for a session without settings (#412). Decided here, not
    // only by the web process's preference.
    RefPtr settings = NetworkProcess::singleton().networkSettingsHaiku(connectionToWebProcess.sessionID());
    if (!settings || settings->isTorHaiku() || settings->usesProxy(url) || WebCore::CurlNetworkSettingsHaiku::isOnionHost(url.host()))
        return nullptr;
    configuration.networkSettings = WTF::move(settings);
#endif
    auto host = url.host().toString();
    if (host.startsWith('[') && host.endsWith(']'))
        host = host.substring(1, host.length() - 2);
    configuration.host = makeUTF8CString(host);
    configuration.port = url.port().value_or(443);
    auto authority = url.hostAndPort();
    configuration.authority = makeUTF8CString(authority);
    auto path = url.path().toString();
    if (path.isEmpty())
        path = "/"_s;
    if (url.hasQuery())
        path = makeString(path, '?', url.query());
    configuration.path = makeUTF8CString(path);

    configuration.headers.append({ makeUTF8CString(String { "origin"_s }), makeUTF8CString(clientOrigin.clientOrigin.toString()) });
    if (!options.protocols.isEmpty()) {
        StringBuilder protocols;
        for (size_t i = 0; i < options.protocols.size(); ++i) {
            if (i)
                protocols.append(", "_s);
            protocols.append('"', options.protocols[i], '"');
        }
        configuration.headers.append({ makeUTF8CString(String { "wt-available-protocols"_s }), makeUTF8CString(protocols.toString()) });
    }
    for (auto& header : additionalHeaders)
        configuration.headers.append({ makeUTF8CString(header.key.convertToASCIILowercase()), makeUTF8CString(header.value) });

    for (auto& hash : options.serverCertificateHashes) {
        if (hash.algorithm == "sha-256"_s)
            configuration.certificateHashes.append(Vector<uint8_t>(hash.value.span()));
    }
    configuration.maxIncomingBidirectionalStreams = options.anticipatedConcurrentIncomingBidirectionalStreams.value_or(100);
    configuration.maxIncomingUnidirectionalStreams = options.anticipatedConcurrentIncomingUnidirectionalStreams.value_or(100);

    RefPtr quicConnection = WebTransportQuicConnectionHaiku::create(WTF::move(configuration));
    if (!quicConnection)
        return nullptr;
    return adoptRef(*new NetworkTransportSession(connectionToWebProcess, identifier, WTF::move(options), quicConnection.releaseNonNull(), WTF::move(url), pageID, WTF::move(clientOrigin)));
}

NetworkTransportSession::NetworkTransportSession(NetworkConnectionToWebProcess& connection, WebTransportSessionIdentifier identifier, WebCore::WebTransportOptions&& options, Ref<WebTransportQuicConnectionHaiku>&& quicConnection, URL&& url, WebKit::WebPageProxyIdentifier pageID, WebCore::ClientOrigin&& clientOrigin)
    : m_connectionToWebProcess(connection)
    , m_identifier(identifier)
    , m_options(WTF::move(options))
    , m_quicConnection(WTF::move(quicConnection))
    , m_url(WTF::move(url))
    , m_pageID(pageID)
    , m_clientOrigin(WTF::move(clientOrigin))
{
}

void NetworkTransportSession::initialize(CompletionHandler<void(std::optional<WebCore::WebTransportConnectionInfo>&&)>&& completionHandler)
{
    m_initializationCompletion = WTF::move(completionHandler);
    m_initializationStartTime = MonotonicTime::now();
    m_quicConnection->start(*this);
}

void NetworkTransportSession::quicDidConnectHaiku(Vector<KeyValuePair<String, String>>&& responseHeaders)
{
    String protocol;
    Vector<KeyValuePair<String, String>> exposedHeaders;
    for (auto& header : responseHeaders) {
        auto name = header.key.convertToASCIILowercase();
        if (name == "wt-protocol"_s) {
            if (auto item = RFC8941::parseItemStructuredFieldValue(header.value)) {
                if (auto* value = std::get_if<String>(&item->first); value && m_options.protocols.contains(*value))
                    protocol = *value;
            }
            continue;
        }
        // Forbidden response header names must never reach WebContent.
        if (!WebCore::isForbiddenResponseHeaderName(name))
            exposedHeaders.append({ WTF::move(name), WTF::move(header.value) });
    }
    completeRequestsAfterInitialization(MonotonicTime::now() - m_initializationStartTime);
    if (auto completion = std::exchange(m_initializationCompletion, { }))
        completion(WebCore::WebTransportConnectionInfo { WTF::move(protocol), WebCore::WebTransportReliabilityMode::SupportsUnreliable, WTF::move(exposedHeaders) });
}

void NetworkTransportSession::quicDidFailToConnectHaiku()
{
    m_sessionClosed = true;
    if (m_initializationState == InitializationState::Waiting)
        completeRequestsAfterInitialization(std::nullopt);
    if (auto completion = std::exchange(m_initializationCompletion, { }))
        completion(std::nullopt);
}

// A certificate OpenSSL could not verify may be one the user trusts for this
// host (Summit's certificate warnings): ask as page loads do.
void NetworkTransportSession::quicNeedsServerTrustHaiku(WebCore::CertificateInfo&& certificateInfo, CompletionHandler<void(bool)>&& completionHandler)
{
    RefPtr connection = m_connectionToWebProcess.get();
    if (!connection)
        return completionHandler(false);
#if !PLATFORM(HAIKU)
    // Android (soup): as its page loads, which do not ask: trusted when the
    // session ignores TLS errors (WebDriver's acceptInsecureCerts) or allows
    // this certificate for the host.
    CheckedPtr session = connection->networkSession();
    if (!session)
        return completionHandler(false);
    auto& soupSession = static_cast<NetworkSessionSoup&>(*session).soupNetworkSession();
    completionHandler(!soupSession.checkTLSErrors(m_url, certificateInfo.certificate().get(), certificateInfo.tlsErrors()));
#else
    WebCore::ResourceError error(CURLE_PEER_FAILED_VERIFICATION, m_url);
    WebCore::AuthenticationChallenge challenge(m_url, certificateInfo, error);
    protect(NetworkProcess::singleton().authenticationManager())->didReceiveAuthenticationChallenge(connection->sessionID(), m_pageID, &m_clientOrigin.topOrigin, challenge, NegotiatedLegacyTLS::No, [completionHandler = WTF::move(completionHandler)](AuthenticationChallengeDisposition disposition, const WebCore::Credential& credential) mutable {
        completionHandler(disposition == AuthenticationChallengeDisposition::UseCredential && !credential.isEmpty());
    });
#endif
}

void NetworkTransportSession::quicDidReceiveDatagramHaiku(Vector<uint8_t>&& datagram)
{
    if (m_sessionClosed)
        return;
    receiveDatagram(datagram.span(), false, std::nullopt);
}

void NetworkTransportSession::quicDidOpenIncomingStreamHaiku(int64_t quicStreamID, bool bidirectional)
{
    if (m_sessionClosed || !quicStreamID || m_streamsByQuicID.contains(quicStreamID))
        return;
    auto type = bidirectional ? NetworkTransportStreamType::Bidirectional : NetworkTransportStreamType::IncomingUnidirectional;
    Ref stream = NetworkTransportStream::create(*this, quicStreamID, type);
    auto identifier = stream->identifier();
    m_streams.set(identifier, stream.copyRef());
    m_streamsByQuicID.set(quicStreamID, identifier);
    if (bidirectional)
        receiveBidirectionalStream(identifier);
    else
        receiveIncomingUnidirectionalStream(identifier);
}

void NetworkTransportSession::quicDidReceiveStreamDataHaiku(int64_t quicStreamID, Vector<uint8_t>&& bytes, bool fin)
{
    if (!quicStreamID)
        return;
    auto identifier = m_streamsByQuicID.getOptional(quicStreamID);
    if (!identifier)
        return;
    if (RefPtr stream = m_streams.get(*identifier))
        stream->didReceiveBytesHaiku(WTF::move(bytes), fin);
}

void NetworkTransportSession::quicDidResetStreamHaiku(int64_t quicStreamID, uint64_t errorCode)
{
    if (!quicStreamID || m_sessionClosed)
        return;
    if (auto identifier = m_streamsByQuicID.getOptional(quicStreamID)) {
        if (RefPtr stream = m_streams.get(*identifier))
            stream->didReceiveResetHaiku(errorCode);
    }
}

void NetworkTransportSession::quicDidStopSendingHaiku(int64_t quicStreamID, uint64_t errorCode)
{
    if (!quicStreamID || m_sessionClosed)
        return;
    if (auto identifier = m_streamsByQuicID.getOptional(quicStreamID)) {
        if (RefPtr stream = m_streams.get(*identifier))
            stream->didReceiveStopSendingHaiku(errorCode);
    }
}

void NetworkTransportSession::quicDidCloseSessionHaiku(std::optional<uint32_t> code, String&& reason)
{
    if (m_sessionClosed)
        return;
    m_sessionClosed = true;
    send(Messages::WebTransportSession::DidFail(WTF::move(code), WTF::move(reason)));
}

void NetworkTransportSession::quicDidDrainHaiku()
{
    if (!m_sessionClosed)
        send(Messages::WebTransportSession::DidDrain());
}

void NetworkTransportSession::sendDatagram(std::optional<WebCore::WebTransportSendGroupIdentifier> identifier, std::span<const uint8_t> data, CompletionHandler<void(std::optional<WebCore::Exception>&&)>&& completionHandler)
{
    if (identifier) {
        m_datagramBytesSent.ensure(*identifier, [] {
            return uint64_t { };
        }).iterator->value += data.size();
    }
    m_quicConnection->sendDatagram(Vector<uint8_t>(data), [completionHandler = WTF::move(completionHandler)](bool) mutable {
        completionHandler(std::nullopt);
    });
}

void NetworkTransportSession::createOutgoingUnidirectionalStream(CompletionHandler<void(std::optional<WebCore::WebTransportStreamIdentifier>)>&& completionHandler)
{
    createStream(NetworkTransportStreamType::OutgoingUnidirectional, WTF::move(completionHandler));
}

void NetworkTransportSession::createBidirectionalStream(CompletionHandler<void(std::optional<WebCore::WebTransportStreamIdentifier>)>&& completionHandler)
{
    createStream(NetworkTransportStreamType::Bidirectional, WTF::move(completionHandler));
}

void NetworkTransportSession::createStream(NetworkTransportStreamType streamType, CompletionHandler<void(std::optional<WebCore::WebTransportStreamIdentifier>)>&& completionHandler)
{
    switch (m_initializationState) {
    case InitializationState::Waiting:
        m_streamRequestsBeforeInitialization.append({ streamType, WTF::move(completionHandler) });
        return;
    case InitializationState::Failed:
        return completionHandler(std::nullopt);
    case InitializationState::Succeeded:
        break;
    }
    if (m_sessionClosed)
        return completionHandler(std::nullopt);
    bool bidirectional = streamType == NetworkTransportStreamType::Bidirectional;
    m_quicConnection->openStream(bidirectional, [weakThis = WeakPtr { *this }, streamType, completionHandler = WTF::move(completionHandler)](std::optional<int64_t> quicStreamID) mutable {
        RefPtr protectedThis = weakThis.get();
        if (!protectedThis || !quicStreamID || !*quicStreamID || protectedThis->m_sessionClosed)
            return completionHandler(std::nullopt);
        Ref stream = NetworkTransportStream::create(*protectedThis, *quicStreamID, streamType);
        auto identifier = stream->identifier();
        protectedThis->m_streams.set(identifier, stream.copyRef());
        protectedThis->m_streamsByQuicID.set(*quicStreamID, identifier);
        completionHandler(identifier);
    });
}

void NetworkTransportSession::terminate(WebCore::WebTransportSessionErrorCode code, UTF8CString&& reason)
{
    m_sessionClosed = true;
    auto streams = std::exchange(m_streams, { });
    m_streamsByQuicID.clear();
    for (auto& stream : streams.values()) {
        m_bytesSentOnClosedStreams += stream->bytesSent();
        m_bytesReceivedOnClosedStreams += stream->bytesReceived();
    }
    m_quicConnection->closeSession(code, WTF::move(reason));
}

bool NetworkTransportSession::isSessionClosed() const
{
    return m_sessionClosed;
}

void NetworkTransportSession::exportKeyingMaterial(std::span<const uint8_t> label, std::span<const uint8_t> context, uint32_t outputLength, CompletionHandler<void(std::optional<Vector<uint8_t>>)>&& completionHandler)
{
    m_quicConnection->exportKeyingMaterial(Vector<uint8_t>(label), Vector<uint8_t>(context), outputLength, [completionHandler = WTF::move(completionHandler)](std::optional<Vector<uint8_t>>&& keyingMaterial) mutable {
        completionHandler(WTF::move(keyingMaterial));
    });
}

} // namespace WebKit
