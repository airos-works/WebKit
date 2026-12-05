/*
 * Copyright (C) 2017 Apple Inc. All rights reserved.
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
#include "RTCIceTransport.h"

#if ENABLE(WEB_RTC)

#include "ContextDestructionObserverInlines.h"
#include "Event.h"
#include "EventNames.h"
#include "EventTargetInlines.h"
#include "RTCPeerConnection.h"
#include "RTCSessionDescription.h"
#include <wtf/TZoneMallocInlines.h>

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(RTCIceTransport);

Ref<RTCIceTransport> RTCIceTransport::create(ScriptExecutionContext& context, UniqueRef<RTCIceTransportBackend>&& backend, RTCPeerConnection& connection, RTCIceComponent component)
{
    auto result = adoptRef(*new RTCIceTransport(context, WTF::move(backend), connection, component));
    result->suspendIfNeeded();
    return result;
}

RTCIceTransport::RTCIceTransport(ScriptExecutionContext& context, UniqueRef<RTCIceTransportBackend>&& backend, RTCPeerConnection& connection, RTCIceComponent component)
    : ActiveDOMObject(&context)
    , m_component(component)
    , m_backend(WTF::move(backend))
    , m_connection(connection)
{
    m_backend->registerClient(*this);
    updateDescriptions(connection.localDescription().get(), connection.remoteDescription());
}

RTCIceTransport::~RTCIceTransport()
{
    m_backend->unregisterClient();
}

ScriptExecutionContext* RTCIceTransport::scriptExecutionContext() const
{
    return ActiveDOMObject::scriptExecutionContext();
}

void RTCIceTransport::stop()
{
    m_isStopped = true;
    m_transportState = RTCIceTransportState::Closed;
    m_selectedCandidatePair = nullptr;
}

bool RTCIceTransport::virtualHasPendingActivity() const
{
    return m_transportState != RTCIceTransportState::Closed && hasEventListeners();
}

void RTCIceTransport::didApplyAnswer()
{
    if (m_hasAppliedAnswer || m_isStopped)
        return;
    m_hasAppliedAnswer = true;
    m_role = m_backend->startObservingRole();
}

void RTCIceTransport::onRoleChanged(RTCIceRole role)
{
    if (!m_isStopped)
        m_role = role;
}

void RTCIceTransport::onStateChanged(RTCIceTransportState state)
{
    queueTaskKeepingObjectAlive(*this, TaskSource::Networking, [state](auto& transport) mutable {
        if (transport.m_isStopped)
            return;

        if (transport.m_transportState == state)
            return;

        transport.m_transportState = state;
        if (state == RTCIceTransportState::Closed)
            transport.m_isStopped = true;
        if (state == RTCIceTransportState::Failed || state == RTCIceTransportState::Closed)
            transport.m_selectedCandidatePair = nullptr;

        if (RefPtr connection = transport.connection())
            connection->processIceTransportStateChange(transport);
    });
}

void RTCIceTransport::onGatheringStateChanged(RTCIceGatheringState state)
{
    queueTaskKeepingObjectAlive(*this, TaskSource::Networking, [state](auto& transport) mutable {
        if (transport.m_isStopped)
            return;

        if (transport.m_gatheringState == state)
            return;

        transport.m_gatheringState = state;
        transport.dispatchEvent(Event::create(eventNames().gatheringstatechangeEvent, Event::CanBubble::Yes, Event::IsCancelable::No));
    });
}

void RTCIceTransport::Description::update(RTCSessionDescription* description)
{
    if (session.get() == description)
        return;
    session = description;
    cache.reset();
}

const RTCIceTransportDescription& RTCIceTransport::Description::info(RTCIceTransport& transport)
{
    if (!cache)
        cache = session ? transport.m_backend->description(*session, transport.component()) : RTCIceTransportDescription { };
    return *cache;
}

void RTCIceTransport::updateDescriptions(RTCSessionDescription* local, RTCSessionDescription* remote)
{
    if (m_isStopped)
        return;
    m_localDescription.update(local);
    m_remoteDescription.update(remote);
}

void RTCIceTransport::onSelectedCandidatePairChanged(RefPtr<RTCIceCandidatePair>&& pair)
{
    queueTaskKeepingObjectAlive(*this, TaskSource::Networking, [pair = WTF::move(pair)](auto& transport) mutable {
        if (transport.m_isStopped || transport.m_selectedCandidatePair == pair)
            return;

        transport.m_selectedCandidatePair = WTF::move(pair);
        transport.dispatchEvent(Event::create(eventNames().selectedcandidatepairchangeEvent, Event::CanBubble::Yes, Event::IsCancelable::No));
    });
}

RTCIceCandidatePair* RTCIceTransport::getSelectedCandidatePair() const
{
    if (m_transportState == RTCIceTransportState::New || m_transportState == RTCIceTransportState::Closed)
        return nullptr;
    return m_selectedCandidatePair.get();
}

} // namespace WebCore

#endif // ENABLE(WEB_RTC)
