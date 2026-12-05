/*
 * Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#include "config.h"
#include "NetworkTransportStream.h"

#include "NetworkTransportSession.h"
#include "WebTransportQuicConnectionHaiku.h"
#include <WebCore/Exception.h>
#include <WebCore/ExceptionCode.h>
#include <WebCore/WebTransportReceiveStreamStats.h>
#include <WebCore/WebTransportSendStreamStats.h>
#include <wtf/CompletionHandler.h>

namespace WebKit {

// The states and the errors reported follow NetworkTransportStreamCocoa.

NetworkTransportStream::NetworkTransportStream(NetworkTransportSession& session, int64_t quicStreamID, NetworkTransportStreamType streamType)
    : m_identifier(WebCore::WebTransportStreamIdentifier::generate())
    , m_session(session)
    , m_streamType(streamType)
    , m_quicStreamID(quicStreamID)
{
    switch (streamType) {
    case NetworkTransportStreamType::Bidirectional:
        m_streamState = NetworkTransportStreamState::Ready;
        break;
    case NetworkTransportStreamType::IncomingUnidirectional:
        m_streamState = NetworkTransportStreamState::WriteClosed;
        break;
    case NetworkTransportStreamType::OutgoingUnidirectional:
        m_streamState = NetworkTransportStreamState::ReadClosed;
        break;
    }
}

void NetworkTransportStream::start(NetworkTransportStreamReadyHandler&& readyHandler)
{
    readyHandler(m_streamType);
}

static WebTransportQuicConnectionHaiku* quicConnection(const WeakPtr<NetworkTransportSession>& session)
{
    RefPtr protectedSession = session.get();
    return protectedSession ? protectedSession->quicConnectionHaiku() : nullptr;
}

void NetworkTransportStream::sendBytes(std::span<const uint8_t> data, bool withFin, CompletionHandler<void(std::optional<WebCore::Exception>&&)>&& completionHandler)
{
    if (m_streamState == NetworkTransportStreamState::WriteClosed || m_streamState == NetworkTransportStreamState::Complete) {
        completionHandler(WebCore::Exception(WebCore::ExceptionCode::InvalidStateError));
        return;
    }
    auto* connection = quicConnection(m_session);
    if (!connection) {
        completionHandler(std::nullopt);
        return;
    }
    connection->sendStreamData(m_quicStreamID, Vector<uint8_t>(data), withFin, [weakThis = WeakPtr { *this }, withFin, bytesSent = data.size(), completionHandler = WTF::move(completionHandler)](bool sent) mutable {
        // A send stream errors only on STOP_SENDING or a session error, which
        // arrive by themselves.
        RefPtr protectedThis = weakThis.get();
        if (!protectedThis || !sent)
            return completionHandler(std::nullopt);
        protectedThis->m_bytesSent += bytesSent;
        if (withFin) {
            switch (protectedThis->m_streamState) {
            case NetworkTransportStreamState::Ready:
                protectedThis->m_streamState = NetworkTransportStreamState::WriteClosed;
                break;
            case NetworkTransportStreamState::ReadClosed:
                protectedThis->m_streamState = NetworkTransportStreamState::Complete;
                break;
            case NetworkTransportStreamState::WriteClosed:
            case NetworkTransportStreamState::Complete:
                break;
            }
        }
        completionHandler(std::nullopt);
    });
}

void NetworkTransportStream::didReceiveBytesHaiku(Vector<uint8_t>&& bytes, bool fin)
{
    if (m_streamState == NetworkTransportStreamState::ReadClosed || m_streamState == NetworkTransportStreamState::Complete)
        return;
    RefPtr session = m_session.get();
    if (!session)
        return;
    m_bytesReceived += bytes.size();
    session->streamReceiveBytes(m_identifier, bytes.span(), fin, std::nullopt);
    if (!fin)
        return;
    switch (m_streamState) {
    case NetworkTransportStreamState::Ready:
        m_streamState = NetworkTransportStreamState::ReadClosed;
        break;
    case NetworkTransportStreamState::WriteClosed:
        m_streamState = NetworkTransportStreamState::Complete;
        break;
    case NetworkTransportStreamState::ReadClosed:
    case NetworkTransportStreamState::Complete:
        break;
    }
}

// The server reset its side: our receiving side errors.
void NetworkTransportStream::didReceiveResetHaiku(uint64_t errorCode)
{
    switch (m_streamState) {
    case NetworkTransportStreamState::Ready:
        m_streamState = NetworkTransportStreamState::ReadClosed;
        break;
    case NetworkTransportStreamState::WriteClosed:
        m_streamState = NetworkTransportStreamState::Complete;
        break;
    case NetworkTransportStreamState::ReadClosed:
    case NetworkTransportStreamState::Complete:
        return;
    }
    RefPtr session = m_session.get();
    if (!session || session->isSessionClosed())
        return;
    session->streamReceiveError(m_identifier, errorCode);
}

// The server stopped reading: our sending side errors.
void NetworkTransportStream::didReceiveStopSendingHaiku(uint64_t errorCode)
{
    switch (m_streamState) {
    case NetworkTransportStreamState::Ready:
        m_streamState = NetworkTransportStreamState::WriteClosed;
        break;
    case NetworkTransportStreamState::ReadClosed:
        m_streamState = NetworkTransportStreamState::Complete;
        break;
    case NetworkTransportStreamState::WriteClosed:
    case NetworkTransportStreamState::Complete:
        return;
    }
    RefPtr session = m_session.get();
    if (!session || session->isSessionClosed())
        return;
    session->streamSendError(m_identifier, errorCode);
}

void NetworkTransportStream::cancelReceive(std::optional<WebCore::WebTransportStreamErrorCode> errorCode)
{
    switch (m_streamState) {
    case NetworkTransportStreamState::Ready:
        m_streamState = NetworkTransportStreamState::ReadClosed;
        break;
    case NetworkTransportStreamState::WriteClosed:
        m_streamState = NetworkTransportStreamState::Complete;
        break;
    case NetworkTransportStreamState::ReadClosed:
    case NetworkTransportStreamState::Complete:
        return;
    }
    if (auto* connection = quicConnection(m_session))
        connection->stopSending(m_quicStreamID, errorCode.value_or(0));
}

void NetworkTransportStream::cancelSend(std::optional<WebCore::WebTransportStreamErrorCode> errorCode)
{
    switch (m_streamState) {
    case NetworkTransportStreamState::Ready:
        m_streamState = NetworkTransportStreamState::WriteClosed;
        break;
    case NetworkTransportStreamState::ReadClosed:
        m_streamState = NetworkTransportStreamState::Complete;
        break;
    case NetworkTransportStreamState::WriteClosed:
    case NetworkTransportStreamState::Complete:
        return;
    }
    if (auto* connection = quicConnection(m_session))
        connection->resetStream(m_quicStreamID, errorCode.value_or(0));
}

void NetworkTransportStream::cancel(std::optional<WebCore::WebTransportStreamErrorCode> errorCode)
{
    auto* connection = quicConnection(m_session);
    bool canRead = m_streamState == NetworkTransportStreamState::Ready || m_streamState == NetworkTransportStreamState::WriteClosed;
    bool canWrite = m_streamState == NetworkTransportStreamState::Ready || m_streamState == NetworkTransportStreamState::ReadClosed;
    m_streamState = NetworkTransportStreamState::Complete;
    if (!connection)
        return;
    if (canRead)
        connection->stopSending(m_quicStreamID, errorCode.value_or(0));
    if (canWrite)
        connection->resetStream(m_quicStreamID, errorCode.value_or(0));
}

WebCore::WebTransportSendStreamStats NetworkTransportStream::getSendStreamStats()
{
    return { m_bytesSent, m_bytesSent, m_bytesSent };
}

WebCore::WebTransportReceiveStreamStats NetworkTransportStream::getReceiveStreamStats()
{
    return { m_bytesReceived, m_bytesReceived };
}

} // namespace WebKit
