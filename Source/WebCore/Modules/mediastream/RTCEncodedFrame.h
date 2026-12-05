/*
 * Copyright (C) 2020-2025 Apple Inc. All rights reserved.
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

#pragma once

#if ENABLE(WEB_RTC)

#include "RTCRtpTransformableFrame.h"
#include <wtf/Ref.h>
#include <wtf/RefCounted.h>
#include <wtf/UniqueRef.h>

namespace JSC {
class ArrayBuffer;
class VM;
}

namespace WebCore {

class ScriptExecutionContext;

class RTCEncodedFrame : public RefCounted<RTCEncodedFrame> {
public:
    virtual ~RTCEncodedFrame() { }

    Ref<JSC::ArrayBuffer> data() const;
    void setData(JSC::ArrayBuffer&);

    enum class ShouldNeuter : bool { No, Yes };
    Ref<RTCRtpTransformableFrame> rtcFrame(JSC::VM&, ShouldNeuter = ShouldNeuter::Yes);

    uint64_t timestamp() const;

    // True once the frame was written to a transform's writable, or its data
    // buffer was detached: such a frame can no longer be copied.
    bool isDetached() const;

    Ref<RTCRtpTransformableFrame> serialize();

protected:
    void readTiming(ScriptExecutionContext&, std::optional<DOMHighResTimeStamp>& receiveTime, std::optional<DOMHighResTimeStamp>& captureTime, std::optional<DOMHighResTimeStamp>& senderCaptureTimeOffset) const;
    static void setTimingOptions(ScriptExecutionContext&, RTCRtpTransformableFrame&, std::optional<DOMHighResTimeStamp> receiveTime, std::optional<DOMHighResTimeStamp> captureTime, std::optional<DOMHighResTimeStamp> senderCaptureTimeOffset);
    explicit RTCEncodedFrame(Ref<RTCRtpTransformableFrame>&&);

    // The frame is about to lose its platform frame: read what script may
    // still ask for afterwards.
    virtual void willBeConsumed() { }

    const Ref<RTCRtpTransformableFrame> m_frame;
    mutable RefPtr<JSC::ArrayBuffer> m_data;
    bool m_isNeutered { false };
    mutable std::optional<uint64_t> m_timestamp;
};

} // namespace WebCore

#endif // ENABLE(WEB_RTC)
