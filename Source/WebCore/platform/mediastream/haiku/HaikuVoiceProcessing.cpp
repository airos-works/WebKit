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

#include "config.h"
#include "HaikuVoiceProcessing.h"

#if ENABLE(MEDIA_STREAM) && PLATFORM(HAIKU) && USE(LIBWEBRTC)

#include "LibWebRTCMacros.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <wtf/MonotonicTime.h>
#include <wtf/NeverDestroyed.h>

WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <webrtc/api/audio/audio_processing.h>
#include <webrtc/api/audio/builtin_audio_processing_builder.h>
#include <webrtc/api/environment/environment_factory.h>
#include <webrtc/common_audio/resampler/include/push_resampler.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END

namespace WebCore {

// From a sample reaching the sound player to it leaving the speakers, plus
// the microphone's buffer: a starting point AEC3 refines.
static constexpr int initialStreamDelayMs = 60;

// The echo reference: one format whatever the outputs play.
static constexpr unsigned referenceRate = 48000;
static constexpr size_t referenceChunk = referenceRate / 100;
// The timeline's ring: half a second.
static constexpr size_t mixFrames = referenceRate / 2;
// The reference goes to the processing this long after "now", so the other
// outputs' buffers for the same moment have landed (a stream's output hands
// on 10 ms at a time, Web Audio's less).
static constexpr int64_t flushMargin = referenceRate * 15 / 1000;
// An output whose samples drift further than this from the clock is placed
// at "now" again.
static constexpr int64_t resyncDistance = referenceRate * 40 / 1000;
// An output that hands on nothing for this long is forgotten.
static constexpr double outputTimeout = 0.5;
// The reference is mixed only while a microphone was processed this recently.
static constexpr double captureTimeout = 1;

struct HaikuVoiceProcessing::RenderOutput {
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(RenderOutput);
public:
    unsigned channels { 0 };
    unsigned rate { 0 };
    // Interleaved samples waiting for a whole 10 ms at the output's rate.
    Vector<float> pending;
    Vector<float> mono;
    Vector<float> resampled;
    std::unique_ptr<webrtc::PushResampler<float>> resampler;
    // Where the next 10 ms go on the timeline.
    int64_t cursor { 0 };
    bool placed { false };
    double lastPush { 0 };
};

static bool voiceTraceEnabled()
{
    static bool enabled = [] {
        const char* value = getenv("SUMMIT_VOICE_TRACE");
        return value && *value && strcmp(value, "0");
    }();
    return enabled;
}

static double nowSeconds()
{
    return MonotonicTime::now().secondsSinceEpoch().value();
}

static int64_t timelinePosition(double seconds)
{
    return static_cast<int64_t>(seconds * referenceRate);
}

// When a microphone was last processed (MonotonicTime seconds).
static std::atomic<double> lastCapture { 0 };

bool HaikuVoiceProcessing::isListening()
{
    return isAvailable() && nowSeconds() - lastCapture.load(std::memory_order_relaxed) <= captureTimeout;
}

bool HaikuVoiceProcessing::isAvailable()
{
    static bool available = [] {
        const char* value = getenv("SUMMIT_VOICE_PROCESSING");
        return !value || strcmp(value, "0");
    }();
    return available;
}

HaikuVoiceProcessing& HaikuVoiceProcessing::singleton()
{
    static NeverDestroyed<HaikuVoiceProcessing> processing;
    return processing;
}

HaikuVoiceProcessing::HaikuVoiceProcessing()
{
    auto processing = webrtc::BuiltinAudioProcessingBuilder().Build(webrtc::CreateEnvironment());
    // Kept for the life of the process.
    m_processing = processing.release();
}

void HaikuVoiceProcessing::configure(bool echoCancellation, bool noiseSuppression, bool autoGainControl)
{
    Locker locker { m_configurationLock };
    if (m_configured && echoCancellation == m_echoCancellation && noiseSuppression == m_noiseSuppression && autoGainControl == m_autoGainControl)
        return;
    m_configured = true;
    m_echoCancellation = echoCancellation;
    m_noiseSuppression = noiseSuppression;
    m_autoGainControl = autoGainControl;

    webrtc::AudioProcessing::Config config;
    config.high_pass_filter.enabled = echoCancellation || noiseSuppression;
    config.echo_canceller.enabled = echoCancellation;
    config.noise_suppression.enabled = noiseSuppression;
    config.noise_suppression.level = webrtc::AudioProcessing::Config::NoiseSuppression::kHigh;
    config.gain_controller2.enabled = autoGainControl;
    config.gain_controller2.adaptive_digital.enabled = autoGainControl;
    m_processing->ApplyConfig(config);
}

void HaikuVoiceProcessing::processCapture(std::span<float> samples, unsigned channels, unsigned sampleRate, bool echoCancellation, bool noiseSuppression, bool autoGainControl)
{
    if (!m_processing || !channels || !sampleRate || samples.size() != size_t(sampleRate / 100) * channels)
        return;
    if (!echoCancellation && !noiseSuppression && !autoGainControl)
        return;
    configure(echoCancellation, noiseSuppression, autoGainControl);
    lastCapture.store(nowSeconds(), std::memory_order_relaxed);
    ++m_captureChunks;

    size_t frames = sampleRate / 100;
    m_capturePlanes.resize(frames * channels);
    Vector<float*, 8> planes;
    for (unsigned channel = 0; channel < channels; ++channel) {
        float* plane = m_capturePlanes.mutableSpan().subspan(channel * frames).data();
        for (size_t frame = 0; frame < frames; ++frame)
            plane[frame] = samples[frame * channels + channel];
        planes.append(plane);
    }

    m_processing->set_stream_delay_ms(initialStreamDelayMs);
    webrtc::StreamConfig config(sampleRate, channels);
    if (m_processing->ProcessStream(planes.span().data(), config, config, planes.span().data()) != webrtc::AudioProcessing::kNoError)
        return;

    for (unsigned channel = 0; channel < channels; ++channel) {
        const float* plane = planes[channel];
        for (size_t frame = 0; frame < frames; ++frame)
            samples[frame * channels + channel] = plane[frame];
    }
    traceIfDue();
}

void HaikuVoiceProcessing::analyzeRender(const void* output, std::span<const float> samples, unsigned channels, unsigned sampleRate)
{
    if (!m_processing || !output || !channels || !sampleRate || samples.empty())
        return;
    double now = nowSeconds();
    if (now - lastCapture.load(std::memory_order_relaxed) > captureTimeout) {
        // Nobody listens: no reference (and no work for pages that only play).
        Locker locker { m_renderLock };
        if (m_mixing) {
            m_renderOutputs.clear();
            m_mixing = false;
        }
        return;
    }
    // 10 ms chunks: rates in hundreds of samples a second.
    if (sampleRate % 100)
        return;

    Locker locker { m_renderLock };
    int64_t nowPosition = timelinePosition(now);
    if (!m_mixing) {
        m_mixing = true;
        m_mix.fill(0, mixFrames);
        m_flushed = nowPosition - flushMargin;
    }

    auto& entry = m_renderOutputs.ensure(output, [] {
        return makeUnique<RenderOutput>();
    }).iterator->value;
    auto& source = *entry;
    if (source.channels != channels || source.rate != sampleRate) {
        source.channels = channels;
        source.rate = sampleRate;
        source.pending.clear();
        source.placed = false;
        source.resampler = nullptr;
        if (sampleRate != referenceRate)
            source.resampler = std::make_unique<webrtc::PushResampler<float>>(sampleRate / 100, referenceChunk, 1);
    }
    source.lastPush = now;
    source.pending.append(samples);

    // The first of these 10 ms belong at "now" give or take the output's
    // buffering; later ones follow on without a gap.
    if (!source.placed || source.cursor < m_flushed || std::abs(source.cursor - nowPosition) > resyncDistance) {
        if (source.placed)
            ++m_outputResyncs;
        source.cursor = std::max(nowPosition, m_flushed);
        source.placed = true;
    }

    size_t chunkFrames = sampleRate / 100;
    size_t chunkSamples = chunkFrames * channels;
    size_t offset = 0;
    while (source.pending.size() - offset >= chunkSamples) {
        auto chunk = source.pending.span().subspan(offset, chunkSamples);
        offset += chunkSamples;
        if (source.cursor + static_cast<int64_t>(referenceChunk) > m_flushed + static_cast<int64_t>(mixFrames))
            break; // Far ahead of the clock: dropped; placed again next time.

        bool silent = true;
        source.mono.resize(chunkFrames);
        for (size_t frame = 0; frame < chunkFrames; ++frame) {
            float sum = 0;
            for (unsigned channel = 0; channel < channels; ++channel)
                sum += chunk[frame * channels + channel];
            source.mono[frame] = sum / channels;
            silent = silent && !sum;
        }
        // Silence adds nothing (a Web Audio context that plays nothing).
        if (!silent) {
            std::span<const float> mono = source.mono.span();
            if (source.resampler) {
                source.resampled.resize(referenceChunk);
                source.resampler->Resample(webrtc::MonoView<const float>(source.mono.span()), webrtc::MonoView<float>(source.resampled.mutableSpan()));
                mono = source.resampled.span();
            }
            for (size_t frame = 0; frame < referenceChunk; ++frame)
                m_mix[(source.cursor + frame) % mixFrames] += mono[frame];
        }
        source.cursor += referenceChunk;
    }
    if (offset)
        source.pending.removeAt(0, offset);

    flushRenderLocked(nowPosition);
}

void HaikuVoiceProcessing::flushRenderLocked(int64_t nowPosition)
{
    double now = nowSeconds();
    m_renderOutputs.removeIf([&](auto& entry) {
        return now - entry.value->lastPush > outputTimeout;
    });
    if (m_renderOutputs.isEmpty()) {
        m_mixing = false;
        return;
    }

    int64_t until = nowPosition - flushMargin;
    if (until - m_flushed > static_cast<int64_t>(mixFrames)) {
        // Nothing was handed on for longer than the ring holds.
        m_mix.fill(0);
        m_flushed = until;
        return;
    }
    m_renderPlane.resize(referenceChunk);
    float* planes[1] = { m_renderPlane.mutableSpan().data() };
    webrtc::StreamConfig config(referenceRate, 1);
    while (m_flushed + static_cast<int64_t>(referenceChunk) <= until) {
        for (size_t frame = 0; frame < referenceChunk; ++frame) {
            float& sample = m_mix[(m_flushed + frame) % mixFrames];
            m_renderPlane[frame] = sample;
            sample = 0;
        }
        m_processing->ProcessReverseStream(planes, config, config, planes);
        m_flushed += referenceChunk;
        ++m_referenceChunks;
    }
}

void HaikuVoiceProcessing::renderEnded(const void* output)
{
    Locker locker { m_renderLock };
    m_renderOutputs.remove(output);
}

void HaikuVoiceProcessing::traceIfDue()
{
    if (!voiceTraceEnabled())
        return;
    double now = nowSeconds();
    double last = m_lastTrace;
    if (last && now - last < 10)
        return;
    m_lastTrace = now;
    if (!last)
        return;
    unsigned outputs;
    {
        Locker locker { m_renderLock };
        outputs = m_renderOutputs.size();
    }
    auto stats = m_processing->GetStatistics();
    fprintf(stderr, "Summit voice: %.1f s: capture %.1f/s, reference %.1f/s from %u output(s), %llu resync(s); delay %d ms, ERLE %.1f dB\n",
        now - last, m_captureChunks.exchange(0) / (now - last), m_referenceChunks.exchange(0) / (now - last), outputs,
        static_cast<unsigned long long>(m_outputResyncs.exchange(0)), stats.delay_ms.value_or(-1), stats.echo_return_loss_enhancement.value_or(NAN));
}

} // namespace WebCore

#endif
