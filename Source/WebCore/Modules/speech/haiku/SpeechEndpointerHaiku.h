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

// The parts of speech recognition on Haiku (Summit #159) that are plain
// arithmetic: bringing captured audio to one channel, deciding where speech
// begins and ends, and reading a WAV file. Only the C++ standard library is
// used, so that tests/EngineSpeechEndpointTests.cpp compiles this file as it
// is, on any machine.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace WebCore {

// Interleaved samples to one channel: the mean of the channels of each frame.
inline void speechDownmixToMono(const float* interleaved, size_t frames, unsigned channels, std::vector<float>& mono)
{
    mono.resize(frames);
    if (!channels) {
        std::fill(mono.begin(), mono.end(), 0.f);
        return;
    }
    if (channels == 1) {
        std::copy(interleaved, interleaved + frames, mono.begin());
        return;
    }
    float scale = 1.f / channels;
    for (size_t frame = 0; frame < frames; ++frame) {
        float sum = 0;
        for (unsigned channel = 0; channel < channels; ++channel)
            sum += interleaved[frame * channels + channel];
        mono[frame] = sum * scale;
    }
}

// Levels are root mean square values of samples between -1 and 1.
struct SpeechEndpointerSettings {
    // The length of the stretches of audio whose level is taken.
    double frameDuration { 0.02 };
    // Sound has to last this long to count as the beginning of speech
    // (a click or a key press does not).
    double speechOnset { 0.12 };
    // Quiet of this length after speech ends what was said.
    double trailingSilence { 0.9 };
    // Nothing quieter is speech, about -50 dBFS.
    float floorLevel { 0.003f };
    // What the background noise is taken to be at most, about -42 dBFS:
    // a level above it is never learned as noise, so speech that goes on
    // from the first sample is still heard as speech.
    float maximumNoiseLevel { 0.008f };
    // Speech begins this far above the background noise, and goes on while
    // the level is this far above it.
    float onsetRatio { 3.5f };
    float releaseRatio { 2.f };
};

// Tells speech from quiet by the level of the sound against the level of the
// background. The background is what the level keeps coming back to: the
// estimate follows a quieter level quickly and a louder one slowly, and
// never above maximumNoiseLevel, so the gaps between words pull it down to
// the room's level while speech raises it only a little. The system's
// recogniser has no voice activity detection, and a recognition that is not
// continuous ends when the person stops speaking.
class SpeechEndpointer {
public:
    enum class Event : uint8_t { SpeechStart, SpeechEnd };

    explicit SpeechEndpointer(const SpeechEndpointerSettings& settings = { })
        : m_settings(settings)
    {
    }

    const SpeechEndpointerSettings& settings() const { return m_settings; }

    // Forgets everything, the background level too.
    void reset()
    {
        m_frameSum = 0;
        m_frameFill = 0;
        m_noiseLevel = -1;
        m_lastLevel = 0;
        m_inSpeech = false;
        m_voicedFrames = 0;
        m_quietFrames = 0;
        m_samples = 0;
        m_lastSpeechSample = 0;
        m_speechStartSample = 0;
        m_everSpoke = false;
    }

    // Samples of one channel. The handler is called with each event and the
    // number of samples of this call that came before it.
    template<typename Handler> void process(const float* samples, size_t count, double sampleRate, Handler&& handler)
    {
        if (sampleRate <= 0)
            return;
        if (sampleRate != m_sampleRate) {
            // Levels and the background stay; the frame in progress does not.
            m_sampleRate = sampleRate;
            m_frameSize = std::max<size_t>(1, static_cast<size_t>(std::lround(sampleRate * m_settings.frameDuration)));
            m_frameSum = 0;
            m_frameFill = 0;
        }
        for (size_t index = 0; index < count; ++index) {
            double sample = samples[index];
            m_frameSum += sample * sample;
            ++m_samples;
            if (++m_frameFill < m_frameSize)
                continue;
            float level = static_cast<float>(std::sqrt(m_frameSum / m_frameFill));
            m_frameSum = 0;
            m_frameFill = 0;
            frameMeasured(level, index + 1, handler);
        }
    }

    bool isInSpeech() const { return m_inSpeech; }
    // Whether speech began at any time since reset().
    bool everSpoke() const { return m_everSpoke; }
    double secondsProcessed() const { return m_sampleRate > 0 ? m_samples / m_sampleRate : 0; }
    // Since the last sound that counted as speech; since reset() when there
    // was none.
    double secondsSinceSpeech() const { return m_sampleRate > 0 ? (m_samples - m_lastSpeechSample) / m_sampleRate : 0; }
    // How long the speech that is going on has lasted.
    double secondsInSpeech() const { return m_inSpeech && m_sampleRate > 0 ? (m_samples - m_speechStartSample) / m_sampleRate : 0; }
    // The level of the last frame, and what the background is taken to be
    // (the floor before any quiet was heard).
    float lastLevel() const { return m_lastLevel; }
    float noiseLevel() const { return std::max(m_noiseLevel, 0.f); }
    float onsetThreshold() const { return std::max(m_settings.floorLevel, noiseLevel() * m_settings.onsetRatio); }
    float releaseThreshold() const { return std::max(m_settings.floorLevel, noiseLevel() * m_settings.releaseRatio); }

private:
    template<typename Handler> void frameMeasured(float level, size_t offset, Handler&& handler)
    {
        m_lastLevel = level;
        learnNoise(level);
        bool voiced = level > (m_inSpeech ? releaseThreshold() : onsetThreshold());

        if (!m_inSpeech) {
            if (!voiced) {
                m_voicedFrames = 0;
                return;
            }
            if (++m_voicedFrames >= frames(m_settings.speechOnset)) {
                m_inSpeech = true;
                m_everSpoke = true;
                m_quietFrames = 0;
                m_speechStartSample = m_samples;
                m_lastSpeechSample = m_samples;
                handler(Event::SpeechStart, offset);
            }
            return;
        }

        if (voiced) {
            m_quietFrames = 0;
            m_lastSpeechSample = m_samples;
            return;
        }
        if (++m_quietFrames >= frames(m_settings.trailingSilence)) {
            m_inSpeech = false;
            m_voicedFrames = 0;
            m_quietFrames = 0;
            handler(Event::SpeechEnd, offset);
        }
    }

    // How many frames a duration is, at least one.
    unsigned frames(double seconds) const
    {
        return std::max(1u, static_cast<unsigned>(std::ceil(seconds / m_settings.frameDuration - 1e-6)));
    }

    void learnNoise(float level)
    {
        level = std::min(level, m_settings.maximumNoiseLevel);
        if (m_noiseLevel < 0) {
            m_noiseLevel = level;
            return;
        }
        // Down to a quieter level within a few frames (one frame of nothing,
        // a dropped buffer, does not make the room silent); up to a louder
        // one in about a second.
        double rate = level < m_noiseLevel ? 0.3 : std::min(1., m_settings.frameDuration);
        m_noiseLevel += (level - m_noiseLevel) * static_cast<float>(rate);
    }

    SpeechEndpointerSettings m_settings;
    double m_sampleRate { 0 };
    size_t m_frameSize { 1 };
    double m_frameSum { 0 };
    size_t m_frameFill { 0 };
    float m_noiseLevel { -1 };
    float m_lastLevel { 0 };
    bool m_inSpeech { false };
    bool m_everSpoke { false };
    unsigned m_voicedFrames { 0 };
    unsigned m_quietFrames { 0 };
    uint64_t m_samples { 0 };
    uint64_t m_lastSpeechSample { 0 };
    uint64_t m_speechStartSample { 0 };
};

// The last stretch of audio that was not taken for speech, so that the
// beginning of a word is not lost to the time it takes to notice it.
class SpeechPreRoll {
public:
    void setCapacity(size_t samples)
    {
        m_capacity = samples;
        trim();
    }

    void append(const float* samples, size_t count)
    {
        if (count >= m_capacity) {
            m_samples.assign(samples + (count - m_capacity), samples + count);
            return;
        }
        m_samples.insert(m_samples.end(), samples, samples + count);
        trim();
    }

    const std::vector<float>& samples() const { return m_samples; }
    void clear() { m_samples.clear(); }

private:
    void trim()
    {
        if (m_samples.size() > m_capacity)
            m_samples.erase(m_samples.begin(), m_samples.begin() + (m_samples.size() - m_capacity));
    }

    std::vector<float> m_samples;
    size_t m_capacity { 0 };
};

// A RIFF/WAVE file's sample format and where its samples are.
struct SpeechWavInfo {
    // 1: integers, 3: floating point
    uint16_t encoding { 0 };
    uint16_t channels { 0 };
    uint16_t bitsPerSample { 0 };
    uint32_t sampleRate { 0 };
    size_t dataOffset { 0 };
    size_t dataSize { 0 };

    size_t bytesPerFrame() const { return static_cast<size_t>(channels) * (bitsPerSample / 8); }
    size_t frameCount() const { return bytesPerFrame() ? dataSize / bytesPerFrame() : 0; }
};

namespace SpeechWavInternal {

inline uint16_t read16(const uint8_t* bytes) { return static_cast<uint16_t>(bytes[0] | (bytes[1] << 8)); }
inline uint32_t read32(const uint8_t* bytes) { return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8) | (static_cast<uint32_t>(bytes[2]) << 16) | (static_cast<uint32_t>(bytes[3]) << 24); }

} // namespace SpeechWavInternal

// Finds the format and the samples of a WAV file in memory: 8, 16, 24 or 32
// bit integers or 32 bit floating point, any number of channels up to 8.
// When it returns false, `error` says why (a string constant).
inline bool speechParseWav(const uint8_t* bytes, size_t size, SpeechWavInfo& info, const char*& error)
{
    using namespace SpeechWavInternal;
    info = { };
    if (size < 12 || std::memcmp(bytes, "RIFF", 4) || std::memcmp(bytes + 8, "WAVE", 4)) {
        error = "not a RIFF/WAVE file";
        return false;
    }
    bool haveFormat = false;
    size_t position = 12;
    while (position + 8 <= size) {
        const uint8_t* chunk = bytes + position;
        size_t chunkSize = read32(chunk + 4);
        size_t body = position + 8;
        if (!std::memcmp(chunk, "fmt ", 4)) {
            if (chunkSize < 16 || body + 16 > size) {
                error = "the format chunk is too short";
                return false;
            }
            info.encoding = read16(bytes + body);
            info.channels = read16(bytes + body + 2);
            info.sampleRate = read32(bytes + body + 4);
            info.bitsPerSample = read16(bytes + body + 14);
            // WAVE_FORMAT_EXTENSIBLE: the encoding is the beginning of the
            // sub-format.
            if (info.encoding == 0xFFFE && chunkSize >= 40 && body + 40 <= size)
                info.encoding = read16(bytes + body + 24);
            haveFormat = true;
        } else if (!std::memcmp(chunk, "data", 4)) {
            if (!haveFormat) {
                error = "the samples come before the format";
                return false;
            }
            info.dataOffset = body;
            // A recording that was cut off, or one written to a pipe, says
            // more than there is.
            info.dataSize = std::min(chunkSize, size - body);
            break;
        }
        // Chunks are padded to an even length.
        size_t next = body + chunkSize + (chunkSize & 1);
        if (next <= position)
            break;
        position = next;
    }
    if (!haveFormat || !info.dataOffset) {
        error = "no samples in the file";
        return false;
    }
    bool integers = info.encoding == 1 && (info.bitsPerSample == 8 || info.bitsPerSample == 16 || info.bitsPerSample == 24 || info.bitsPerSample == 32);
    bool floats = info.encoding == 3 && info.bitsPerSample == 32;
    if (!integers && !floats) {
        error = "only 8, 16, 24 and 32 bit PCM and 32 bit float are read";
        return false;
    }
    if (!info.channels || info.channels > 8 || info.sampleRate < 4000 || info.sampleRate > 384000) {
        error = "the channel count or the sample rate is out of range";
        return false;
    }
    info.dataSize -= info.dataSize % info.bytesPerFrame();
    error = nullptr;
    return true;
}

// `frames` frames of the file from `firstFrame` on, as interleaved float.
// Returns the number of frames converted (fewer at the end of the file).
inline size_t speechConvertWavFrames(const uint8_t* bytes, const SpeechWavInfo& info, size_t firstFrame, size_t frames, std::vector<float>& interleaved)
{
    using namespace SpeechWavInternal;
    size_t available = info.frameCount();
    if (firstFrame >= available) {
        interleaved.clear();
        return 0;
    }
    frames = std::min(frames, available - firstFrame);
    size_t count = frames * info.channels;
    interleaved.resize(count);
    const uint8_t* in = bytes + info.dataOffset + firstFrame * info.bytesPerFrame();
    if (info.encoding == 3) {
        for (size_t i = 0; i < count; ++i) {
            uint32_t bits = read32(in + i * 4);
            float value;
            std::memcpy(&value, &bits, sizeof(value));
            interleaved[i] = value;
        }
        return frames;
    }
    switch (info.bitsPerSample) {
    case 8:
        for (size_t i = 0; i < count; ++i)
            interleaved[i] = (static_cast<int>(in[i]) - 128) / 128.f;
        break;
    case 16:
        for (size_t i = 0; i < count; ++i)
            interleaved[i] = static_cast<int16_t>(read16(in + i * 2)) / 32768.f;
        break;
    case 24:
        for (size_t i = 0; i < count; ++i) {
            // Into the upper three bytes, so that the sign comes along.
            int32_t value = static_cast<int32_t>((static_cast<uint32_t>(in[i * 3]) << 8) | (static_cast<uint32_t>(in[i * 3 + 1]) << 16) | (static_cast<uint32_t>(in[i * 3 + 2]) << 24));
            interleaved[i] = value / 2147483648.f;
        }
        break;
    case 32:
        for (size_t i = 0; i < count; ++i)
            interleaved[i] = static_cast<int32_t>(read32(in + i * 4)) / 2147483648.f;
        break;
    }
    return frames;
}

} // namespace WebCore
