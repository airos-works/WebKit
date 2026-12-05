/*
 * Copyright (C) 2020-2025 Apple Inc. All rights reserved.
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
#include "LibWebRTCRtpTransformableFrame.h"
#include "LibWebRTCUtils.h"
#include <algorithm>
#include <cmath>
#include <wtf/TZoneMallocInlines.h>

#if ENABLE(WEB_RTC) && USE(LIBWEBRTC)

WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN

#include <webrtc/api/frame_transformer_factory.h>
#include <webrtc/api/frame_transformer_interface.h>
#include <webrtc/system_wrappers/include/clock.h>

WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(LibWebRTCRtpTransformableFrame);

static MonotonicTime captureTimeInLocalClock(const webrtc::TransformableFrameInterface& frame, webrtc::Timestamp time)
{
    if (frame.GetDirection() != webrtc::TransformableFrameInterface::Direction::kReceiver)
        return MonotonicTime::fromRawSeconds(time.seconds<double>());

    // A received capture time carries the capturer's NTP clock reading. Map
    // its era to the nearest local NTP reading, retaining any sender clock skew.
    auto* clock = webrtc::Clock::GetRealTimeClock();
    auto now = clock->CurrentTime();
    auto ntpNow = clock->ConvertTimestampToNtpTime(now);
    auto ntpNowUs = webrtc::UQ32x32ToInt64Us(static_cast<uint64_t>(ntpNow));
    constexpr double ntpEraSeconds = 4294967296.0;
    auto delta = std::remainder((time.us() - ntpNowUs) / 1000000.0, ntpEraSeconds);
    return MonotonicTime::fromRawSeconds(now.seconds<double>() + delta);
}

LibWebRTCRtpTransformableFrame::LibWebRTCRtpTransformableFrame(std::unique_ptr<webrtc::TransformableFrameInterface>&& frame, bool isAudio)
    : m_rtcFrame(WTF::move(frame))
    , m_isAudio(isAudio)
{
    if (auto time = m_rtcFrame->ReceiveTime(); time && time->IsFinite())
        m_timing.receiveTime = RTCEncodedFrameTimestamp { MonotonicTime::fromRawSeconds(time->seconds<double>()) };
    if (auto time = m_rtcFrame->CaptureTime(); time && time->IsFinite())
        m_timing.captureTime = RTCEncodedFrameTimestamp { captureTimeInLocalClock(*m_rtcFrame, *time) };
    if (auto offset = m_rtcFrame->SenderCaptureTimeOffset(); offset && offset->IsFinite())
        m_timing.senderCaptureTimeOffset = offset->ms<double>();
}

LibWebRTCRtpTransformableFrame::~LibWebRTCRtpTransformableFrame() = default;

std::unique_ptr<webrtc::TransformableFrameInterface> LibWebRTCRtpTransformableFrame::takeRTCFrame()
{
    return WTF::move(m_rtcFrame);
}

std::span<const uint8_t> LibWebRTCRtpTransformableFrame::data() const
{
    if (!m_rtcFrame)
        return { };
    return m_rtcFrame->GetData();
}

void LibWebRTCRtpTransformableFrame::setData(std::span<const uint8_t> data)
{
    if (m_rtcFrame)
        m_rtcFrame->SetData(data);
}

bool LibWebRTCRtpTransformableFrame::isKeyFrame() const
{
    ASSERT(m_rtcFrame);
    auto* videoFrame = static_cast<webrtc::TransformableVideoFrameInterface*>(m_rtcFrame.get());
    return videoFrame && videoFrame->IsKeyFrame();
}

NODELETE static std::optional<uint32_t> timestampFromRtpTimestampInfo(const webrtc::RtpTimestampInfo& timestampInfo)
{
    if (auto* timestamp = std::get_if<webrtc::RtpTimestampWithOffset>(&timestampInfo))
        return timestamp->value;
    return std::nullopt;
}

uint64_t LibWebRTCRtpTransformableFrame::timestamp() const
{
    return m_rtcFrame ? timestampFromRtpTimestampInfo(m_rtcFrame->GetRtpTimestampInfo()).value_or(0) : 0;
}

RTCEncodedAudioFrameMetadata LibWebRTCRtpTransformableFrame::audioMetadata() const
{
    if (!m_rtcFrame)
        return { };

    Vector<uint32_t> cssrcs;
    auto& audioFrame = static_cast<webrtc::TransformableAudioFrameInterface&>(*m_rtcFrame);
    auto audioLevel = m_audioLevelOverride;
    if (!audioLevel) {
        if (auto level = audioFrame.AudioLevel())
            audioLevel = linearAudioLevelFromRTP(*level);
    }
    std::optional<uint16_t> sequenceNumber;
    if (m_rtcFrame->GetDirection() == webrtc::TransformableFrameInterface::Direction::kReceiver) {
        auto contributingSources = audioFrame.GetContributingSources();
        cssrcs = Vector<uint32_t>(contributingSources.size(), [&](size_t cptr) {
            return contributingSources[cptr];
        });
        sequenceNumber = audioFrame.SequenceNumber();
    }
    return { m_rtcFrame->GetSsrc(), m_rtcFrame->GetPayloadType(), WTF::move(cssrcs), sequenceNumber, timestampFromRtpTimestampInfo(m_rtcFrame->GetRtpTimestampInfo()), fromStdString(m_rtcFrame->GetMimeType()), { }, audioLevel };
}

RTCEncodedVideoFrameMetadata LibWebRTCRtpTransformableFrame::videoMetadata() const
{
    if (!m_rtcFrame)
        return { };
    auto* videoFrame = static_cast<webrtc::TransformableVideoFrameInterface*>(m_rtcFrame.get());
    auto metadata = videoFrame->Metadata();

    std::optional<int64_t> frameId;
    if (metadata.GetFrameId())
        frameId = *metadata.GetFrameId();

    Vector<int64_t> dependencies;
    if (auto frameDependencies = metadata.GetDependencies()) {
        for (auto value : *frameDependencies)
            dependencies.append(value);
    }

    Vector<uint32_t> cssrcs;
    if (m_rtcFrame->GetDirection() == webrtc::TransformableFrameInterface::Direction::kReceiver) {
        auto rtcCssrcs = metadata.GetCsrcs();
        cssrcs = Vector<uint32_t>(rtcCssrcs.size(), [&](size_t cptr) {
            return rtcCssrcs[cptr];
        });
    }

    std::optional<int64_t> timestamp;
    if (auto presentationTimestamp = m_rtcFrame->GetPresentationTimestamp())
        timestamp = presentationTimestamp->us();
    return { frameId, WTF::move(dependencies), metadata.GetWidth(), metadata.GetHeight(), metadata.GetSpatialIndex(), metadata.GetTemporalIndex(), m_rtcFrame->GetSsrc(), m_rtcFrame->GetPayloadType(), WTF::move(cssrcs), timestamp, timestampFromRtpTimestampInfo(m_rtcFrame->GetRtpTimestampInfo()), fromStdString(m_rtcFrame->GetMimeType()) };
}

Ref<RTCRtpTransformableFrame> LibWebRTCRtpTransformableFrame::clone()
{
    std::unique_ptr<webrtc::TransformableFrameInterface> rtcClone;
    if (m_isAudio)
        rtcClone = webrtc::CloneAudioFrame(static_cast<webrtc::TransformableAudioFrameInterface*>(m_rtcFrame.get()));
    else
        rtcClone = webrtc::CloneVideoFrame(static_cast<webrtc::TransformableVideoFrameInterface*>(m_rtcFrame.get()));
    auto clone = adoptRef(*new LibWebRTCRtpTransformableFrame(WTF::move(rtcClone), m_isAudio));
    clone->m_timing = m_timing;
    clone->m_audioLevelOverride = m_audioLevelOverride;
    return clone;
}

void LibWebRTCRtpTransformableFrame::setCaptureTime(MonotonicTime time)
{
    auto microseconds = time.secondsSinceEpoch().microseconds();
    if (m_rtcFrame && m_rtcFrame->CanSetCaptureTime() && microseconds >= 0 && microseconds < static_cast<double>(std::numeric_limits<int64_t>::max()))
        m_rtcFrame->SetCaptureTime(webrtc::Timestamp::Micros(static_cast<int64_t>(microseconds)));
}

void LibWebRTCRtpTransformableFrame::setOptions(const RTCEncodedAudioFrameMetadata& metadata)
{
    ASSERT(m_isAudio);
    if (metadata.audioLevel) {
        m_audioLevelOverride = metadata.audioLevel;
        auto& audioFrame = static_cast<webrtc::TransformableAudioFrameInterface&>(*m_rtcFrame);
        if (audioFrame.CanSetAudioLevel()) {
            auto level = *metadata.audioLevel;
            auto decibelsBelowFullScale = level > 0 ? std::clamp(std::round(-20 * std::log10(level)), 0.0, 127.0) : 127.0;
            audioFrame.SetAudioLevel(static_cast<uint8_t>(decibelsBelowFullScale));
        }
    }
    // FIXME: Support more metadata.
    if (metadata.rtpTimestamp)
        m_rtcFrame->SetRTPTimestamp(*metadata.rtpTimestamp);
}

void LibWebRTCRtpTransformableFrame::setOptions(const RTCEncodedVideoFrameMetadata& newMetadata)
{
    ASSERT(!m_isAudio);
    auto rtcMetadata = static_cast<webrtc::TransformableVideoFrameInterface*>(m_rtcFrame.get())->Metadata();

    if (newMetadata.frameId)
        rtcMetadata.SetFrameId(*newMetadata.frameId);
    // FIXME: newMetadata.dependencies
    if (newMetadata.width)
        rtcMetadata.SetWidth(*newMetadata.width);
    if (newMetadata.height)
        rtcMetadata.SetHeight(*newMetadata.height);
    // FIXME: newMetadata.spatialIndex
    if (newMetadata.temporalIndex)
        rtcMetadata.SetTemporalIndex(*newMetadata.temporalIndex);
    if (newMetadata.synchronizationSource)
        rtcMetadata.SetSsrc(*newMetadata.synchronizationSource);
    // FIXME: newMetadata.payloadType
    // FIXME: newMetadata.contributingSources
    if (newMetadata.rtpTimestamp)
        m_rtcFrame->SetRTPTimestamp(*newMetadata.rtpTimestamp);
    // FIXME: newMetadata.mimeType

    static_cast<webrtc::TransformableVideoFrameInterface*>(m_rtcFrame.get())->SetMetadata(WTF::move(rtcMetadata));
}

} // namespace WebCore

#endif // ENABLE(WEB_RTC) && USE(LIBWEBRTC)
