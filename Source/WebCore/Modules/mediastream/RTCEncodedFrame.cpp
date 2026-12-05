/*
 * Copyright (C) 2020 Apple Inc. All rights reserved.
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
#include "RTCEncodedFrame.h"

#if ENABLE(WEB_RTC)

#include "Document.h"
#include "LocalDOMWindow.h"
#include "Performance.h"
#include "WorkerGlobalScope.h"
#include <JavaScriptCore/JSCInlines.h>
#include <JavaScriptCore/StrongInlines.h>

namespace WebCore {

RTCEncodedFrame::RTCEncodedFrame(Ref<RTCRtpTransformableFrame>&& frame)
    : m_frame(WTF::move(frame))
{
}

Ref<JSC::ArrayBuffer> RTCEncodedFrame::data() const
{
    // A consumed frame always has its (detached) buffer: see rtcFrame().
    if (!m_data)
        m_data = JSC::ArrayBuffer::create(m_frame->data());
    return *m_data;
}

void RTCEncodedFrame::setData(JSC::ArrayBuffer& buffer)
{
    m_data = buffer;
}

static RefPtr<Performance> framePerformance(ScriptExecutionContext& context)
{
    if (auto* worker = dynamicDowncast<WorkerGlobalScope>(context))
        return worker->performance();
    if (RefPtr window = downcast<Document>(context).window())
        return window->performance();
    return nullptr;
}

static std::optional<DOMHighResTimeStamp> relativeFrameTime(const std::optional<RTCEncodedFrameTimestamp>& time, Performance& performance)
{
    if (!time)
        return std::nullopt;
    if (time->scriptOffset)
        return *time->scriptOffset + (time->origin - performance.monotonicTimeFromRelativeTime(0)).milliseconds();
    return performance.relativeTimeFromTimeOriginInReducedResolution(time->origin);
}

void RTCEncodedFrame::readTiming(ScriptExecutionContext& context, std::optional<DOMHighResTimeStamp>& receiveTime, std::optional<DOMHighResTimeStamp>& captureTime, std::optional<DOMHighResTimeStamp>& senderCaptureTimeOffset) const
{
    const auto& timing = m_frame->timing();
    senderCaptureTimeOffset = timing.senderCaptureTimeOffset;
    if (RefPtr performance = framePerformance(context)) {
        receiveTime = relativeFrameTime(timing.receiveTime, *performance);
        captureTime = relativeFrameTime(timing.captureTime, *performance);
    }
}

void RTCEncodedFrame::setTimingOptions(ScriptExecutionContext& context, RTCRtpTransformableFrame& frame, std::optional<DOMHighResTimeStamp> receiveTime, std::optional<DOMHighResTimeStamp> captureTime, std::optional<DOMHighResTimeStamp> senderCaptureTimeOffset)
{
    auto& timing = frame.timing();
    if (senderCaptureTimeOffset)
        timing.senderCaptureTimeOffset = senderCaptureTimeOffset;
    if (!receiveTime && !captureTime)
        return;
    if (RefPtr performance = framePerformance(context)) {
        auto origin = performance->monotonicTimeFromRelativeTime(0);
        if (receiveTime)
            timing.receiveTime = RTCEncodedFrameTimestamp { origin, receiveTime };
        if (captureTime) {
            timing.captureTime = RTCEncodedFrameTimestamp { origin, captureTime };
            frame.setCaptureTime(performance->monotonicTimeFromRelativeTime(*captureTime));
        }
    }
}

uint64_t RTCEncodedFrame::timestamp() const
{
    if (!m_timestamp)
        m_timestamp = m_frame->timestamp();
    return *m_timestamp;
}

Ref<RTCRtpTransformableFrame> RTCEncodedFrame::rtcFrame(JSC::VM& vm, ShouldNeuter shouldNeuter)
{
    if (shouldNeuter == ShouldNeuter::Yes && !m_isNeutered) {
        // The platform frame leaves with the write, so keep the values that
        // have to outlive it (the timestamp, the metadata).
        timestamp();
        willBeConsumed();

        m_isNeutered = true;
        if (m_data)
            protect(m_frame)->setData(protect(m_data)->span());
        else {
            // Script has not read the data yet. It gets a detached buffer
            // from now on, as it does when it read the data before the write.
            m_data = JSC::ArrayBuffer::create(static_cast<size_t>(0U), 1);
        }

        JSC::ArrayBufferContents emptyBuffer;
        protect(m_data)->transferTo(vm, emptyBuffer);
    }
    return m_frame;
}

bool RTCEncodedFrame::isDetached() const
{
    return m_isNeutered || (m_data && m_data->isDetached());
}

Ref<RTCRtpTransformableFrame> RTCEncodedFrame::serialize()
{
    ASSERT(!isDetached());
    auto clone = m_frame->clone();
    if (m_data)
        clone->setData(protect(m_data)->span());
    return clone;
}

} // namespace WebCore

#endif // ENABLE(WEB_RTC)
