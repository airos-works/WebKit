/*
 * Copyright (C) 2026 Summit contributors.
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
 * THIS SOFTWARE IS PROVIDED BY THE AUTHORS ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 */

#pragma once

#if ENABLE(MEDIA_STREAM) && PLATFORM(HAIKU) && USE(LIBWEBRTC)

#include <memory>
#include <span>
#include <wtf/HashMap.h>
#include <wtf/Lock.h>
#include <wtf/Vector.h>

namespace webrtc {
class AudioProcessing;
template<typename T> class scoped_refptr;
}

namespace WebCore {

// Echo cancellation, noise suppression and gain control for the microphone
// (libwebrtc's audio processing module, AEC3), as the other browsers do for
// calls: what the page plays (streams and Web Audio) is the echo to remove
// from what the microphone hears. One per web process.
//
// The echo reference is one stream in one format (48 kHz mono): every output
// of the process is mixed into it on a timeline that follows the clock, as
// the system mixer mixes them for the speakers. The audio processing module
// rebuilds all of its parts (echo canceller, noise suppressor, gain control)
// whenever the reference's format changes, so the outputs cannot take turns
// handing it their own: a stream played at 48 kHz and a Web Audio context at
// the mixer's 192 kHz did that at every buffer, and the microphone's sound
// went out crackling (laptop, Teams, 3 November 2026).
class HaikuVoiceProcessing {
    WTF_MAKE_NONCOPYABLE(HaikuVoiceProcessing);
public:
    static HaikuVoiceProcessing& singleton();
    // SUMMIT_VOICE_PROCESSING=0 turns it off.
    static bool isAvailable();
    // Whether a microphone was processed in the last second: outputs hand
    // on what they play only then.
    static bool isListening();

    // The microphone's samples, interleaved, exactly 10 ms of them; processed
    // in place. Called on the capture thread.
    void processCapture(std::span<float>, unsigned channels, unsigned sampleRate, bool echoCancellation, bool noiseSuppression, bool autoGainControl);

    // What one output (identified by the pointer) sends to the speakers,
    // interleaved, any length, as it hands it on; any thread. Ignored unless
    // a microphone is being processed.
    void analyzeRender(const void* output, std::span<const float>, unsigned channels, unsigned sampleRate);
    // The output stopped or went away.
    void renderEnded(const void* output);

private:
    friend class NeverDestroyed<HaikuVoiceProcessing>;
    HaikuVoiceProcessing();
    ~HaikuVoiceProcessing() = delete;

    struct RenderOutput;

    void configure(bool echoCancellation, bool noiseSuppression, bool autoGainControl);
    void flushRenderLocked(int64_t now) WTF_REQUIRES_LOCK(m_renderLock);
    void traceIfDue();

    webrtc::AudioProcessing* m_processing { nullptr };
    Lock m_configurationLock;
    bool m_echoCancellation { false };
    bool m_noiseSuppression { false };
    bool m_autoGainControl { false };
    bool m_configured { false };

    // Capture side: planes for the float interface.
    Vector<float> m_capturePlanes;
    // Render side: the outputs and the reference they are mixed into, a
    // ring of frames indexed by their position on the timeline (frames at
    // 48 kHz since the clock's origin).
    Lock m_renderLock;
    HashMap<const void*, std::unique_ptr<RenderOutput>> m_renderOutputs WTF_GUARDED_BY_LOCK(m_renderLock);
    Vector<float> m_mix WTF_GUARDED_BY_LOCK(m_renderLock);
    Vector<float> m_renderPlane WTF_GUARDED_BY_LOCK(m_renderLock);
    // Up to here the reference went to the audio processing module.
    int64_t m_flushed WTF_GUARDED_BY_LOCK(m_renderLock) { 0 };
    bool m_mixing WTF_GUARDED_BY_LOCK(m_renderLock) { false };

    // SUMMIT_VOICE_TRACE=1: counts, printed every ten seconds.
    std::atomic<uint64_t> m_captureChunks { 0 };
    std::atomic<uint64_t> m_referenceChunks { 0 };
    std::atomic<uint64_t> m_outputResyncs { 0 };
    std::atomic<double> m_lastTrace { 0 };
};

} // namespace WebCore

#endif
