/*
 * Copyright (C) 2016 Ericsson AB. All rights reserved.
 * Copyright (C) 2017-2025 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer
 *    in the documentation and/or other materials provided with the
 *    distribution.
 * 3. Neither the name of Ericsson nor the names of its contributors
 *    may be used to endorse or promote products derived from this
 *    software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#pragma once

#if ENABLE(WEB_RTC)

#include "ActiveDOMObject.h"
#include "EventTarget.h"
#include "EventTargetInterfaces.h"
#include "RTCIceCandidatePair.h"
#include "RTCIceComponent.h"
#include "RTCIceGatheringState.h"
#include "RTCIceTransportBackend.h"
#include "RTCIceTransportState.h"
#include "RTCPeerConnection.h"
#include <wtf/RefCounted.h>
#include <wtf/RefPtr.h>

namespace WebCore {

class RTCPeerConnection;

class RTCIceTransport : public RefCounted<RTCIceTransport>, public ActiveDOMObject, public EventTarget, public RTCIceTransportBackendClient {
    WTF_MAKE_TZONE_ALLOCATED(RTCIceTransport);
public:
    static Ref<RTCIceTransport> create(ScriptExecutionContext&, UniqueRef<RTCIceTransportBackend>&&, RTCPeerConnection&, RTCIceComponent);
    ~RTCIceTransport();

    // ContextDestructionObserver.
    void ref() const final { RefCounted::ref(); }
    void deref() const final { RefCounted::deref(); }
    USING_CAN_MAKE_WEAKPTR(EventTarget);

    RTCIceRole role() const { return m_role; }
    void didApplyAnswer();
    void checkForClosure() { m_backend->checkForClosure(); }
    void close() { stop(); }
    RTCIceComponent component() const { return m_component; }
    RTCIceTransportState state() const { return m_transportState; }
    RTCIceGatheringState gatheringState() const { return m_gatheringState; }

    const RTCIceTransportBackend& backend() const LIFETIME_BOUND { return m_backend.get(); }
    RefPtr<RTCPeerConnection> connection() const { return m_connection; }

    using Parameters = RTCIceParameters;
    const Vector<Ref<RTCIceCandidate>>& getLocalCandidates() { return m_localDescription.info(*this).candidates; }
    const Vector<Ref<RTCIceCandidate>>& getRemoteCandidates() { return m_remoteDescription.info(*this).candidates; }
    const std::optional<Parameters>& getLocalParameters() { return m_localDescription.info(*this).parameters; }
    const std::optional<Parameters>& getRemoteParameters() { return m_remoteDescription.info(*this).parameters; }
    RTCIceCandidatePair* getSelectedCandidatePair() const;
    void updateDescriptions(RTCSessionDescription* local, RTCSessionDescription* remote);

private:
    RTCIceTransport(ScriptExecutionContext&, UniqueRef<RTCIceTransportBackend>&&, RTCPeerConnection&, RTCIceComponent);

    // EventTarget
    enum EventTargetInterfaceType eventTargetInterface() const final { return EventTargetInterfaceType::RTCIceTransport; }
    NODELETE ScriptExecutionContext* scriptExecutionContext() const final;
    void refEventTarget() final { ref(); }
    void derefEventTarget() final { deref(); }

    // ActiveDOMObject.
    NODELETE void stop() final;
    NODELETE bool virtualHasPendingActivity() const final;

    // RTCIceTransportBackendClient
    void onRoleChanged(RTCIceRole) final;
    void onStateChanged(RTCIceTransportState) final;
    void onGatheringStateChanged(RTCIceGatheringState) final;
    void onSelectedCandidatePairChanged(RefPtr<RTCIceCandidatePair>&&) final;

    struct Description {
        void update(RTCSessionDescription*);
        const RTCIceTransportDescription& info(RTCIceTransport&);

        RefPtr<RTCSessionDescription> session;
        std::optional<RTCIceTransportDescription> cache;
    };
    Description m_localDescription;
    Description m_remoteDescription;
    const RTCIceComponent m_component;
    RTCIceRole m_role { RTCIceRole::Unknown };
    bool m_hasAppliedAnswer { false };
    bool m_isStopped { false };
    const UniqueRef<RTCIceTransportBackend> m_backend;
    WeakPtr<RTCPeerConnection, WeakPtrImplWithEventTargetData> m_connection;
    RTCIceTransportState m_transportState { RTCIceTransportState::New };
    RTCIceGatheringState m_gatheringState { RTCIceGatheringState::New };
    RefPtr<RTCIceCandidatePair> m_selectedCandidatePair;
};

} // namespace WebCore

SPECIALIZE_TYPE_TRAITS_EVENTTARGET(RTCIceTransport)

#endif // ENABLE(WEB_RTC)
