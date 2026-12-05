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

#if ENABLE(WEB_CODECS) && PLATFORM(HAIKU)

#include "AudioDecoder.h"
#include "AudioEncoder.h"
#include "AudioSampleFormat.h"
#include "PlatformRawAudioData.h"
#include "SharedBuffer.h"

namespace WebCore {

// WebCodecs' AudioData: the samples in the format the page gave (so a copy
// in that format is exact), converted when another format is asked for.
class PlatformRawAudioDataHaiku final : public PlatformRawAudioData {
public:
    static Ref<PlatformRawAudioDataHaiku> create(Ref<SharedBuffer>&& data, AudioSampleFormat format, float sampleRate, int64_t timestamp, size_t numberOfFrames, size_t numberOfChannels)
    {
        return adoptRef(*new PlatformRawAudioDataHaiku(WTF::move(data), format, sampleRate, timestamp, numberOfFrames, numberOfChannels));
    }

    constexpr MediaPlatformType platformType() const final { return MediaPlatformType::Haiku; }
    AudioSampleFormat format() const final { return m_format; }
    size_t sampleRate() const final { return m_sampleRate; }
    size_t numberOfChannels() const final { return m_numberOfChannels; }
    size_t numberOfFrames() const final { return m_numberOfFrames; }
    std::optional<uint64_t> duration() const final;
    int64_t timestamp() const final { return m_timestamp; }
    // As the GStreamer port: stereo is front left and right, other counts have no speaker positions.
    MediaChannelLayout channelLayout() const final
    {
        if (m_numberOfChannels == 2)
            return { .kind = MediaChannelLayout::Kind::Positional, .mask = webAudioChannelBit(WebAudioChannel::FrontLeft) | webAudioChannelBit(WebAudioChannel::FrontRight) };
        return { .kind = MediaChannelLayout::Kind::Discrete };
    }
    size_t memoryCost() const final { return m_data->size(); }

    std::span<const uint8_t> bytes() const { return m_data->span(); }

private:
    PlatformRawAudioDataHaiku(Ref<SharedBuffer>&& data, AudioSampleFormat format, float sampleRate, int64_t timestamp, size_t numberOfFrames, size_t numberOfChannels)
        : m_data(WTF::move(data))
        , m_format(format)
        , m_sampleRate(sampleRate)
        , m_timestamp(timestamp)
        , m_numberOfFrames(numberOfFrames)
        , m_numberOfChannels(numberOfChannels)
    {
    }

    const Ref<SharedBuffer> m_data;
    const AudioSampleFormat m_format;
    const size_t m_sampleRate;
    const int64_t m_timestamp;
    const size_t m_numberOfFrames;
    const size_t m_numberOfChannels;
};

// Opus through libopus (the copy in the libwebrtc tree MediaRecorder uses).
bool isWebCodecsAudioCodecSupportedHaiku(StringView codec);
Ref<AudioDecoder::CreatePromise> createWebCodecsAudioDecoderHaiku(const String& codec, const AudioDecoder::Config&, AudioDecoder::OutputCallback&&);
Ref<AudioEncoder::CreatePromise> createWebCodecsAudioEncoderHaiku(const String& codec, const AudioEncoder::Config&, AudioEncoder::DescriptionCallback&&, AudioEncoder::OutputCallback&&);

} // namespace WebCore

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::PlatformRawAudioDataHaiku)
static bool isType(const WebCore::PlatformRawAudioData& data) { return data.platformType() == WebCore::MediaPlatformType::Haiku; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // ENABLE(WEB_CODECS) && PLATFORM(HAIKU)
