/*
 * Copyright (C) 2021 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1.  Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 * 2.  Redistributions in binary form must reproduce the above copyright
 *     notice, this list of conditions and the following disclaimer in the
 *     documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS BE LIABLE FOR ANY
 * DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
 * ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "LibWebRTCIceTransportBackend.h"

#if ENABLE(WEB_RTC) && USE(LIBWEBRTC)

#include "LibWebRTCProvider.h"
#include "LibWebRTCUtils.h"
#include "RTCIceCandidatePair.h"
#include <wtf/TZoneMallocInlines.h>

ALLOW_UNUSED_PARAMETERS_BEGIN

#include <webrtc/api/jsep.h>
#include <webrtc/p2p/base/ice_transport_internal.h>
#include <webrtc/pc/session_description.h>
#include <webrtc/rtc_base/thread.h>

ALLOW_UNUSED_PARAMETERS_END

#include <wtf/ThreadSafeRefCounted.h>
#include <wtf/ThreadSafeWeakPtr.h>

namespace WebCore {

NODELETE static inline RTCIceTransportState toRTCIceTransportState(webrtc::IceTransportState state)
{
    switch (state) {
    case webrtc::IceTransportState::kNew:
        return RTCIceTransportState::New;
    case webrtc::IceTransportState::kChecking:
        return RTCIceTransportState::Checking;
    case webrtc::IceTransportState::kConnected:
        return RTCIceTransportState::Connected;
    case webrtc::IceTransportState::kFailed:
        return RTCIceTransportState::Failed;
    case webrtc::IceTransportState::kCompleted:
        return RTCIceTransportState::Completed;
    case webrtc::IceTransportState::kDisconnected:
        return RTCIceTransportState::Disconnected;
    case webrtc::IceTransportState::kClosed:
        return RTCIceTransportState::Closed;
    }

    RELEASE_ASSERT_NOT_REACHED();
}

NODELETE static inline RTCIceGatheringState toRTCIceGatheringState(webrtc::IceGatheringState state)
{
    switch (state) {
    case webrtc::IceGatheringState::kIceGatheringNew:
        return RTCIceGatheringState::New;
    case webrtc::IceGatheringState::kIceGatheringGathering:
        return RTCIceGatheringState::Gathering;
    case webrtc::IceGatheringState::kIceGatheringComplete:
        return RTCIceGatheringState::Complete;
    }

    RELEASE_ASSERT_NOT_REACHED();
}

class LibWebRTCIceTransportBackendObserver final : public ThreadSafeRefCountedAndCanMakeThreadSafeWeakPtr<LibWebRTCIceTransportBackendObserver> {
public:
    static Ref<LibWebRTCIceTransportBackendObserver> create(RTCIceTransportBackendClient& client, Ref<webrtc::IceTransportInterface> backend) { return adoptRef(*new LibWebRTCIceTransportBackendObserver(client, WTF::move(backend))); }

    void start();
    RTCIceRole startObservingRole();
    void checkForClosure();
    String transportName();
    void stop();

private:
    LibWebRTCIceTransportBackendObserver(RTCIceTransportBackendClient&, Ref<webrtc::IceTransportInterface>&&);

    void onIceTransportStateChanged(webrtc::IceTransportInternal*);
    void onGatheringStateChanged(webrtc::IceTransportInternal*);
    void onNetworkRouteChanged(std::optional<webrtc::NetworkRoute>);

    void processSelectedCandidatePairChanged(const webrtc::Candidate&, const webrtc::Candidate&);

    // Accessed on the network thread, including after the transport is retired.
    std::string m_transportName;
    const Ref<webrtc::IceTransportInterface> m_backend;
    WeakPtr<RTCIceTransportBackendClient> m_client;
};

LibWebRTCIceTransportBackendObserver::LibWebRTCIceTransportBackendObserver(RTCIceTransportBackendClient& client, Ref<webrtc::IceTransportInterface>&& backend)
    : m_backend(WTF::move(backend))
    , m_client(client)
{
}

void LibWebRTCIceTransportBackendObserver::start()
{
    LibWebRTCProvider::callOnWebRTCNetworkThread([this, protectedThis = Ref { *this }]() mutable {
        auto* internal = m_backend->internal();
        if (!internal)
            return;
        m_transportName = internal->transport_name();
        internal->SubscribeIceTransportStateChanged(this, [weakThis = ThreadSafeWeakPtr { * this }](auto* transport) {
            if (RefPtr protectedThis = weakThis.get())
                protectedThis->onIceTransportStateChanged(transport);
        });

        internal->AddGatheringStateCallback(this, [weakThis = ThreadSafeWeakPtr { * this }](auto* transport) {
            if (RefPtr protectedThis = weakThis.get())
                protectedThis->onGatheringStateChanged(transport);
        });

        internal->SubscribeNetworkRouteChanged(this, [weakThis = ThreadSafeWeakPtr { * this }](auto&& route) {
            if (RefPtr protectedThis = weakThis.get())
                protectedThis->onNetworkRouteChanged(WTF::move(route));
        });

        auto transportState = internal->GetIceTransportState();
        // We start observing a bit late and might miss the checking state. Synthesize it as needed.
        if (transportState > webrtc::IceTransportState::kChecking && transportState != webrtc::IceTransportState::kClosed) {
            callOnMainThread([protectedThis = Ref { *this }] {
                if (RefPtr client = protectedThis->m_client.get())
                    client->onStateChanged(RTCIceTransportState::Checking);
            });
        }
        callOnMainThread([protectedThis = Ref { *this }, transportState, gatheringState = internal->gathering_state()] {
            RefPtr client = protectedThis->m_client.get();
            if (!client)
                return;
            client->onStateChanged(toRTCIceTransportState(transportState));
            client->onGatheringStateChanged(toRTCIceGatheringState(gatheringState));
        });

        if (auto candidatePair = internal->GetSelectedCandidatePair())
            processSelectedCandidatePairChanged(candidatePair->local, candidatePair->remote);
    });
}

static RTCIceRole toRTCIceRole(webrtc::IceRole role)
{
    switch (role) {
    case webrtc::ICEROLE_CONTROLLING:
        return RTCIceRole::Controlling;
    case webrtc::ICEROLE_CONTROLLED:
        return RTCIceRole::Controlled;
    case webrtc::ICEROLE_UNKNOWN:
        return RTCIceRole::Unknown;
    }
    RELEASE_ASSERT_NOT_REACHED();
}

RTCIceRole LibWebRTCIceTransportBackendObserver::startObservingRole()
{
    // Snapshot and subscribe on the owning thread before the answer becomes visible to script.
    return LibWebRTCProvider::networkThread().BlockingCall([this] {
        auto* internal = m_backend->internal();
        if (!internal)
            return RTCIceRole::Unknown;
        internal->AddRoleChangedCallback(this, [weakThis = ThreadSafeWeakPtr { *this }](webrtc::IceRole role) {
            callOnMainThread([weakThis, role] {
                RefPtr observer = weakThis.get();
                if (observer) {
                    if (RefPtr client = observer->m_client.get())
                        client->onRoleChanged(toRTCIceRole(role));
                }
            });
        });
        return toRTCIceRole(internal->GetIceRole());
    });
}

String LibWebRTCIceTransportBackendObserver::transportName()
{
    return LibWebRTCProvider::networkThread().BlockingCall([this] {
        if (m_transportName.empty()) {
            if (auto* internal = m_backend->internal())
                m_transportName = internal->transport_name();
        }
        return fromStdString(m_transportName).isolatedCopy();
    });
}

void LibWebRTCIceTransportBackendObserver::checkForClosure()
{
    LibWebRTCProvider::callOnWebRTCNetworkThread([protectedThis = Ref { *this }] {
        // libwebrtc retains transports needed for rollback. Clear() detaches
        // the public handle only when the native transport is actually retired.
        if (protectedThis->m_backend->internal())
            return;
        callOnMainThread([protectedThis] {
            if (RefPtr client = protectedThis->m_client.get())
                client->onStateChanged(RTCIceTransportState::Closed);
        });
    });
}

void LibWebRTCIceTransportBackendObserver::stop()
{
    m_client = nullptr;
    LibWebRTCProvider::callOnWebRTCNetworkThread([this, protectedThis = Ref { *this }] {
        auto* internal = m_backend->internal();
        if (!internal)
            return;
        internal->RemoveRoleChangedCallback(this);
        internal->RemoveGatheringStateCallback(this);
        internal->UnsubscribeNetworkRouteChanged(this);
    });
}

void LibWebRTCIceTransportBackendObserver::onIceTransportStateChanged(webrtc::IceTransportInternal* internal)
{
    callOnMainThread([protectedThis = Ref { *this }, state = internal->GetIceTransportState()] {
        if (RefPtr client = protectedThis->m_client.get())
            client->onStateChanged(toRTCIceTransportState(state));
    });
}

void LibWebRTCIceTransportBackendObserver::onGatheringStateChanged(webrtc::IceTransportInternal* internal)
{
    callOnMainThread([protectedThis = Ref { *this }, state = internal->gathering_state()] {
        if (RefPtr client = protectedThis->m_client.get())
            client->onGatheringStateChanged(toRTCIceGatheringState(state));
    });
}

void LibWebRTCIceTransportBackendObserver::onNetworkRouteChanged(std::optional<webrtc::NetworkRoute>)
{
    if (auto selectedPair = m_backend->internal()->GetSelectedCandidatePair()) {
        processSelectedCandidatePairChanged(selectedPair->local_candidate(), selectedPair->remote_candidate());
        return;
    }
    callOnMainThread([protectedThis = Ref { *this }] {
        if (RefPtr client = protectedThis->m_client.get())
            client->onSelectedCandidatePairChanged(nullptr);
    });
}

void LibWebRTCIceTransportBackendObserver::processSelectedCandidatePairChanged(const webrtc::Candidate& local, const webrtc::Candidate& remote)
{
    callOnMainThread([protectedThis = Ref { *this }, localSdp = fromStdString(local.ToCandidateAttribute(true)).isolatedCopy(), remoteSdp = fromStdString(remote.ToCandidateAttribute(true)).isolatedCopy(), localFields = convertIceCandidate(local).isolatedCopy(), remoteFields = convertIceCandidate(remote).isolatedCopy()]() mutable {
        RefPtr client = protectedThis->m_client.get();
        if (!client)
            return;

        auto local = RTCIceCandidate::create(localSdp, emptyString(), WTF::move(localFields));
        auto remote = RTCIceCandidate::create(remoteSdp, emptyString(), WTF::move(remoteFields));
        client->onSelectedCandidatePairChanged(RTCIceCandidatePair::create(WTF::move(local), WTF::move(remote)));
    });
}

WTF_MAKE_TZONE_ALLOCATED_IMPL(LibWebRTCIceTransportBackend);

LibWebRTCIceTransportBackend::LibWebRTCIceTransportBackend(webrtc::scoped_refptr<webrtc::IceTransportInterface>&& backend)
    : m_backend(toRef(WTF::move(backend)))
{
}

LibWebRTCIceTransportBackend::~LibWebRTCIceTransportBackend() = default;

void LibWebRTCIceTransportBackend::registerClient(RTCIceTransportBackendClient& client)
{
    ASSERT(!m_observer);
    lazyInitialize(m_observer, LibWebRTCIceTransportBackendObserver::create(client, m_backend.get()));
    m_observer->start();
}

RTCIceRole LibWebRTCIceTransportBackend::startObservingRole()
{
    return m_observer->startObservingRole();
}

RTCIceTransportDescription LibWebRTCIceTransportBackend::description(const RTCSessionDescription& description, RTCIceComponent component)
{
    if (m_transportName.isNull())
        m_transportName = m_observer->transportName();
    if (m_transportName.isEmpty())
        return { };

    auto parsed = parseSessionDescription(description, nullptr);
    if (!parsed)
        return { };
    const auto& contents = parsed->description()->contents();
    auto section = std::ranges::find(contents, makeUTF8CString(m_transportName).toStdString(), &webrtc::ContentInfo::mid);
    if (section == contents.end() || section->rejected)
        return { };
    const auto* transport = parsed->description()->GetTransportDescriptionByName(section->mid());
    if (!transport)
        return { };

    RTCIceTransportDescription result;
    result.parameters = RTCIceParameters { fromStdString(transport->ice_ufrag), fromStdString(transport->ice_pwd) };
    size_t index = section - contents.begin();
    std::optional<unsigned short> mLineIndex;
    if (index <= std::numeric_limits<unsigned short>::max())
        mLineIndex = static_cast<unsigned short>(index);
    if (auto* candidates = parsed->candidates(index)) {
        for (auto& candidate : candidates->candidates()) {
            auto fields = convertIceCandidate(candidate->candidate());
            if (fields.component == component)
                result.candidates.append(RTCIceCandidate::create(fromStdString(candidate->ToString()), m_transportName, WTF::move(fields), mLineIndex));
        }
    }
    return result;
}

void LibWebRTCIceTransportBackend::checkForClosure()
{
    m_observer->checkForClosure();
}

void LibWebRTCIceTransportBackend::unregisterClient()
{
    ASSERT(m_observer);
    m_observer->stop();
}

} // namespace WebCore

#endif // ENABLE(WEB_RTC) && USE(LIBWEBRTC)
