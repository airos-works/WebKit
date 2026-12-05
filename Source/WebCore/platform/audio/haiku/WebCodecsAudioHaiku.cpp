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
#include "WebCodecsAudioHaiku.h"

#if ENABLE(WEB_CODECS) && PLATFORM(HAIKU) && USE(LIBWEBRTC)

#include "WebCodecsAudioDataAlgorithms.h"
#include <dlfcn.h>
#include <opus.h>
#include <wtf/Deque.h>

WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <webrtc/common_audio/resampler/include/push_resampler.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END
#include <wtf/StdLibExtras.h>
#include <wtf/WorkQueue.h>
#include <wtf/text/MakeString.h>

namespace WebCore {

// AudioData.

std::optional<uint64_t> PlatformRawAudioDataHaiku::duration() const
{
    if (!m_sampleRate)
        return std::nullopt;
    return m_numberOfFrames * 1000000 / m_sampleRate;
}

RefPtr<PlatformRawAudioData> PlatformRawAudioData::create(Ref<SharedBuffer>&& data, AudioSampleFormat format, float sampleRate, int64_t timestamp, size_t numberOfFrames, size_t numberOfChannels)
{
    // WebCodecsAudioData checks that the buffer holds every sample.
    return PlatformRawAudioDataHaiku::create(WTF::move(data), format, sampleRate, timestamp, numberOfFrames, numberOfChannels);
}

void PlatformRawAudioData::copyTo(std::span<uint8_t> destination, AudioSampleFormat format, size_t planeIndex, std::optional<size_t> frameOffset, std::optional<size_t>, unsigned long copyElementCount)
{
    // computeCopyElementCount (WebCodecsAudioDataAlgorithms) checks the arguments.
    auto& audio = downcast<PlatformRawAudioDataHaiku>(*this);
    auto sourceFormat = audio.format();
    auto bytes = audio.bytes();
    size_t channels = numberOfChannels();
    size_t frames = numberOfFrames();
    size_t offset = std::min(frameOffset.value_or(0), frames);
    size_t sampleSize = computeBytesPerSample(sourceFormat);
    bool sourceInterleaved = isAudioSampleFormatInterleaved(sourceFormat);

    // The same samples: a copy (planar and interleaved mono are the same).
    if (sourceFormat == format || (audioSampleElementFormat(sourceFormat) == audioSampleElementFormat(format) && channels == 1)) {
        size_t frameSize = sourceInterleaved ? sampleSize * channels : sampleSize;
        size_t start = (sourceInterleaved ? 0 : planeIndex * frames * sampleSize) + offset * frameSize;
        size_t length = copyElementCount * sampleSize;
        RELEASE_ASSERT(start + length <= bytes.size() && length <= destination.size());
        memcpySpan(destination, bytes.subspan(start, length));
        return;
    }

    auto convert = [&](PlaneData planes) {
        if (isAudioSampleFormatInterleaved(format)) {
            copyToInterleaved(WTF::move(planes), destination, format, copyElementCount);
            return;
        }
        WTF::switchOn(audioElementSpan(format, destination), [&]<typename D>(std::span<D> target) {
            switchOn(planes, [&](auto& source) {
                if (planeIndex >= source.size() || source[planeIndex].size() < copyElementCount || target.size() < copyElementCount)
                    return;
                for (size_t i = 0; i < copyElementCount; ++i)
                    target[i] = convertAudioSample<D>(source[planeIndex][i]);
            });
        });
    };

    // The source's planes from the offset on; interleaved samples are
    // separated first.
    auto mutableBytes = unsafeMakeSpan(const_cast<uint8_t*>(bytes.data()), bytes.size());
    WTF::switchOn(audioElementSpan(sourceFormat, mutableBytes), [&]<typename S>(std::span<S> samples) {
        size_t count = frames - offset;
        Vector<Vector<S>> separated;
        Vector<std::span<S>> planes;
        if (sourceInterleaved) {
            separated.resize(channels);
            for (size_t channel = 0; channel < channels; ++channel) {
                separated[channel].resize(count);
                for (size_t frame = 0; frame < count; ++frame)
                    separated[channel][frame] = samples[(offset + frame) * channels + channel];
                planes.append(separated[channel].mutableSpan());
            }
        } else {
            for (size_t channel = 0; channel < channels; ++channel)
                planes.append(samples.subspan(channel * frames + offset, count));
        }
        convert(PlaneData { WTF::move(planes) });
    });
}

// Opus.

static bool isOpusSampleRate(uint64_t rate)
{
    return rate == 8000 || rate == 12000 || rate == 16000 || rate == 24000 || rate == 48000;
}

// Other rates (44.1 kHz above all) go through libopus at 48 kHz: resampled in
// 10 ms pieces for encoding, and decoded as 48 kHz audio, as WebCodecs allows.
static bool isResampledOpusRate(uint64_t rate)
{
    return !isOpusSampleRate(rate) && rate >= 8000 && rate <= 192000 && !(rate % 100);
}

static unsigned opusCodecRate(uint64_t rate)
{
    return isOpusSampleRate(rate) ? rate : 48000;
}

// AAC and MP3 through FFmpeg (libavcodec), loaded when first needed, as for
// WebRTC's H.264 (LibWebRTCH264DecoderHaiku.cpp): only functions are looked
// up, and only the leading members of AVPacket and AVFrame are used.
namespace {

struct AVPacketPrefix {
    void* buf;
    int64_t pts;
    int64_t dts;
    uint8_t* data;
    int size;
};

struct AVFramePrefix {
    uint8_t* data[8];
    int linesize[8];
    uint8_t** extendedData;
    int width;
    int height;
    int sampleCount;
    int format;
};

// AVSampleFormat values, unchanged since FFmpeg 1.
enum : int { sampleU8, sampleS16, sampleS32, sampleFloat, sampleDouble, sampleU8Planar, sampleS16Planar, sampleS32Planar, sampleFloatPlanar, sampleDoublePlanar };

constexpr int averrorEAGAIN = EDOM > 0 ? -EAGAIN : EAGAIN;

struct FFmpegAudio {
    void* (*findDecoderByName)(const char*);
    void* (*allocContext)(const void*);
    int (*open)(void*, const void*, void**);
    void (*freeContext)(void**);
    void* (*allocPacket)();
    void (*freePacket)(void**);
    int (*sendPacket)(void*, const void*);
    int (*receiveFrame)(void*, void*);
    void* (*allocFrame)();
    void (*freeFrame)(void**);
    void (*flushBuffers)(void*);

    // Encoding, when the libraries are FFmpeg 6 or 8: AVFrame's channel
    // layout and sample rate are past the prefix, at offsets of those
    // versions (libavutil 58 and 60), as is the codec context's sample
    // format (no AVOption sets it); the rest of the context is set up
    // through AVOptions.
    bool canEncode { false };
    size_t frameChannelLayoutOffset { 0 };
    size_t frameSampleRateOffset { 0 };
    size_t contextSampleFormatOffset { 0 };
    // AVCodecContext::extradata and extradata_size: FLAC's and Vorbis's
    // headers (the WebCodecs description), for those versions only.
    size_t contextExtradataOffset { 0 };
    void* (*mallocz)(size_t) { nullptr };
    void* (*findEncoderByName)(const char*);
    int (*sendFrame)(void*, const void*);
    int (*receivePacket)(void*, void*);
    void (*unrefPacket)(void*);
    int (*setOptionInt)(void*, const char*, int64_t, int);
    int (*setOptionChannelLayout)(void*, const char*, const void*, int);
    int (*getOptionInt)(void*, const char*, int, int64_t*);
    int (*setOption)(void*, const char*, const char*, int) { nullptr };
    void (*defaultChannelLayout)(void*, int);
    void (*uninitChannelLayout)(void*);
    int (*frameGetBuffer)(void*, int);
    void (*unrefFrame)(void*);

    static const FFmpegAudio* load()
    {
        static const FFmpegAudio* loaded = [] () -> const FFmpegAudio* {
            void* avcodec = nullptr;
            for (const char* name : { "libavcodec.so.62", "libavcodec.so.61", "libavcodec.so.60", "libavcodec.so.59", "libavcodec.so.58" }) {
                if ((avcodec = dlopen(name, RTLD_NOW | RTLD_LOCAL)))
                    break;
            }
            void* avutil = nullptr;
            for (const char* name : { "libavutil.so.60", "libavutil.so.59", "libavutil.so.58", "libavutil.so.57", "libavutil.so.56" }) {
                if ((avutil = dlopen(name, RTLD_NOW | RTLD_LOCAL)))
                    break;
            }
            if (!avcodec || !avutil)
                return nullptr;
            auto* ffmpeg = new FFmpegAudio;
            bool complete = true;
            auto find = [&](void* library, const char* name) {
                void* symbol = dlsym(library, name);
                complete = complete && symbol;
                return symbol;
            };
            ffmpeg->findDecoderByName = reinterpret_cast<void* (*)(const char*)>(find(avcodec, "avcodec_find_decoder_by_name"));
            ffmpeg->allocContext = reinterpret_cast<void* (*)(const void*)>(find(avcodec, "avcodec_alloc_context3"));
            ffmpeg->open = reinterpret_cast<int (*)(void*, const void*, void**)>(find(avcodec, "avcodec_open2"));
            ffmpeg->freeContext = reinterpret_cast<void (*)(void**)>(find(avcodec, "avcodec_free_context"));
            ffmpeg->allocPacket = reinterpret_cast<void* (*)()>(find(avcodec, "av_packet_alloc"));
            ffmpeg->freePacket = reinterpret_cast<void (*)(void**)>(find(avcodec, "av_packet_free"));
            ffmpeg->sendPacket = reinterpret_cast<int (*)(void*, const void*)>(find(avcodec, "avcodec_send_packet"));
            ffmpeg->receiveFrame = reinterpret_cast<int (*)(void*, void*)>(find(avcodec, "avcodec_receive_frame"));
            ffmpeg->allocFrame = reinterpret_cast<void* (*)()>(find(avutil, "av_frame_alloc"));
            ffmpeg->freeFrame = reinterpret_cast<void (*)(void**)>(find(avutil, "av_frame_free"));
            ffmpeg->flushBuffers = reinterpret_cast<void (*)(void*)>(find(avcodec, "avcodec_flush_buffers"));
            if (!complete) {
                delete ffmpeg;
                return nullptr;
            }
            auto* avcodecVersion = reinterpret_cast<unsigned (*)()>(dlsym(avcodec, "avcodec_version"));
            auto* avutilVersion = reinterpret_cast<unsigned (*)()>(dlsym(avutil, "avutil_version"));
            unsigned avcodecMajor = avcodecVersion ? avcodecVersion() >> 16 : 0;
            unsigned avutilMajor = avutilVersion ? avutilVersion() >> 16 : 0;
            if (avcodecMajor == 60 && avutilMajor == 58) {
                ffmpeg->frameChannelLayoutOffset = 448;
                ffmpeg->frameSampleRateOffset = 208;
                ffmpeg->contextSampleFormatOffset = 360;
                ffmpeg->contextExtradataOffset = 88;
            } else if (avcodecMajor == 62 && avutilMajor == 60) {
                ffmpeg->frameChannelLayoutOffset = 384;
                ffmpeg->frameSampleRateOffset = 180;
                ffmpeg->contextSampleFormatOffset = 348;
                ffmpeg->contextExtradataOffset = 72;
            }
            if (ffmpeg->frameChannelLayoutOffset) {
                ffmpeg->mallocz = reinterpret_cast<void* (*)(size_t)>(dlsym(avutil, "av_mallocz"));
                if (!ffmpeg->mallocz)
                    ffmpeg->contextExtradataOffset = 0;
                complete = true;
                ffmpeg->findEncoderByName = reinterpret_cast<void* (*)(const char*)>(find(avcodec, "avcodec_find_encoder_by_name"));
                ffmpeg->sendFrame = reinterpret_cast<int (*)(void*, const void*)>(find(avcodec, "avcodec_send_frame"));
                ffmpeg->receivePacket = reinterpret_cast<int (*)(void*, void*)>(find(avcodec, "avcodec_receive_packet"));
                ffmpeg->unrefPacket = reinterpret_cast<void (*)(void*)>(find(avcodec, "av_packet_unref"));
                ffmpeg->setOptionInt = reinterpret_cast<int (*)(void*, const char*, int64_t, int)>(find(avutil, "av_opt_set_int"));
                ffmpeg->setOptionChannelLayout = reinterpret_cast<int (*)(void*, const char*, const void*, int)>(find(avutil, "av_opt_set_chlayout"));
                ffmpeg->getOptionInt = reinterpret_cast<int (*)(void*, const char*, int, int64_t*)>(find(avutil, "av_opt_get_int"));
                ffmpeg->setOption = reinterpret_cast<int (*)(void*, const char*, const char*, int)>(find(avutil, "av_opt_set"));
                ffmpeg->defaultChannelLayout = reinterpret_cast<void (*)(void*, int)>(find(avutil, "av_channel_layout_default"));
                ffmpeg->uninitChannelLayout = reinterpret_cast<void (*)(void*)>(find(avutil, "av_channel_layout_uninit"));
                ffmpeg->frameGetBuffer = reinterpret_cast<int (*)(void*, int)>(find(avutil, "av_frame_get_buffer"));
                ffmpeg->unrefFrame = reinterpret_cast<void (*)(void*)>(find(avutil, "av_frame_unref"));
                ffmpeg->canEncode = complete;
            }
            return ffmpeg;
        }();
        return loaded;
    }
};

} // namespace

static bool isAACCodec(StringView codec)
{
    return codec == "mp4a.40.2"_s || codec == "mp4a.40.02"_s || codec == "mp4a.40.5"_s || codec == "mp4a.40.05"_s || codec == "mp4a.40.29"_s;
}

// FFmpeg's decoder for a WebCodecs audio codec string.
static const char* ffmpegDecoderName(StringView codec)
{
    if (isAACCodec(codec))
        return "aac";
    if (codec == "mp3"_s)
        return "mp3float";
    if (codec == "flac"_s)
        return "flac";
    if (codec == "vorbis"_s)
        return "vorbis";
    return nullptr;
}

// FLAC and Vorbis decoders need their headers (the description) as extradata.
static bool needsExtradata(StringView codec)
{
    return codec == "flac"_s || codec == "vorbis"_s;
}

// WebCodecs' PCM codecs (https://w3c.github.io/webcodecs/pcm_codec_registration.html):
// interleaved little-endian samples, A-law and mu-law bytes.
enum class PCMCodec : uint8_t { U8, S16, S24, S32, F32, ALaw, MuLaw };

static std::optional<PCMCodec> pcmCodec(StringView codec)
{
    if (codec == "pcm-u8"_s)
        return PCMCodec::U8;
    if (codec == "pcm-s16"_s)
        return PCMCodec::S16;
    if (codec == "pcm-s24"_s)
        return PCMCodec::S24;
    if (codec == "pcm-s32"_s)
        return PCMCodec::S32;
    if (codec == "pcm-f32"_s)
        return PCMCodec::F32;
    if (codec == "alaw"_s)
        return PCMCodec::ALaw;
    if (codec == "ulaw"_s)
        return PCMCodec::MuLaw;
    return std::nullopt;
}

static size_t pcmSampleSize(PCMCodec codec)
{
    switch (codec) {
    case PCMCodec::U8: case PCMCodec::ALaw: case PCMCodec::MuLaw: return 1;
    case PCMCodec::S16: return 2;
    case PCMCodec::S24: return 3;
    case PCMCodec::S32: case PCMCodec::F32: return 4;
    }
    return 1;
}

// G.711, as ITU-T's reference code expands and compresses it.
static int16_t aLawToLinear(uint8_t value)
{
    value ^= 0x55;
    int segment = (value & 0x70) >> 4;
    int sample = (value & 0x0f) << 4;
    sample += segment ? 0x108 : 8;
    if (segment > 1)
        sample <<= segment - 1;
    return (value & 0x80) ? sample : -sample;
}

static int16_t muLawToLinear(uint8_t value)
{
    value = ~value;
    int sample = (((value & 0x0f) << 3) + 0x84) << ((value & 0x70) >> 4);
    return (value & 0x80) ? 0x84 - sample : sample - 0x84;
}

static uint8_t linearToALaw(int16_t sample)
{
    int value = sample >> 3;
    uint8_t mask = value >= 0 ? 0xd5 : 0x55;
    if (value < 0)
        value = -value - 1;
    static constexpr std::array<int, 8> ends { 0x1f, 0x3f, 0x7f, 0xff, 0x1ff, 0x3ff, 0x7ff, 0xfff };
    int segment = 0;
    while (segment < 8 && value > ends[segment])
        ++segment;
    if (segment == 8)
        return 0x7f ^ mask;
    uint8_t result = segment << 4;
    result |= segment < 2 ? (value >> 1) & 0x0f : (value >> segment) & 0x0f;
    return result ^ mask;
}

static uint8_t linearToMuLaw(int16_t sample)
{
    int value = sample >> 2;
    uint8_t mask = 0xff;
    if (value < 0) {
        value = -value;
        mask = 0x7f;
    }
    value = std::min(value, 8159) + 0x21;
    static constexpr std::array<int, 8> ends { 0x3f, 0x7f, 0xff, 0x1ff, 0x3ff, 0x7ff, 0xfff, 0x1fff };
    int segment = 0;
    while (segment < 8 && value > ends[segment])
        ++segment;
    if (segment == 8)
        return 0x7f ^ mask;
    return ((segment << 4) | ((value >> (segment + 1)) & 0x0f)) ^ mask;
}

bool isWebCodecsAudioCodecSupportedHaiku(StringView codec)
{
    if (codec == "opus"_s || pcmCodec(codec))
        return true;
    auto* name = ffmpegDecoderName(codec);
    auto* ffmpeg = name ? FFmpegAudio::load() : nullptr;
    if (ffmpeg && needsExtradata(codec) && !ffmpeg->contextExtradataOffset)
        return false;
    return ffmpeg && ffmpeg->findDecoderByName(name);
}

// FFmpeg's encoder for a WebCodecs audio codec string: AAC LC and FLAC
// (FFmpeg's own), HE-AAC (v1 and v2, Fraunhofer's FDK), MP3 (LAME) and
// Vorbis (libvorbis), when the libraries have them.
static const char* ffmpegEncoderName(StringView codec)
{
    if (codec == "mp4a.40.2"_s || codec == "mp4a.40.02"_s)
        return "aac";
    if (codec == "mp4a.40.5"_s || codec == "mp4a.40.05"_s || codec == "mp4a.40.29"_s)
        return "libfdk_aac";
    if (codec == "mp3"_s)
        return "libmp3lame";
    if (codec == "flac"_s)
        return "flac";
    if (codec == "vorbis"_s)
        return "libvorbis";
    return nullptr;
}

// ISO 14496-3's sampling frequency index, or 15 for a rate not in its table.
static unsigned aacFrequencyIndex(unsigned sampleRate)
{
    static constexpr std::array rates { 96000u, 88200u, 64000u, 48000u, 44100u, 32000u, 24000u, 22050u, 16000u, 12000u, 11025u, 8000u, 7350u };
    auto found = std::ranges::find(rates, sampleRate);
    return found == rates.end() ? 15 : found - rates.begin();
}

// An AAC LC AudioSpecificConfig: the description of a raw AAC stream.
static Vector<uint8_t> aacAudioSpecificConfig(unsigned sampleRate, unsigned channels)
{
    unsigned frequencyIndex = aacFrequencyIndex(sampleRate);
    unsigned channelConfiguration = channels == 8 ? 7 : channels;
    uint64_t bits = 2;
    unsigned length = 5;
    auto append = [&](uint64_t value, unsigned count) {
        bits = (bits << count) | value;
        length += count;
    };
    append(frequencyIndex, 4);
    if (frequencyIndex == 15)
        append(sampleRate, 24);
    append(channelConfiguration, 4);
    append(0, 3); // 1024-sample frames, no core coder, no extension.
    unsigned padded = (length + 7) / 8 * 8;
    bits <<= padded - length;
    Vector<uint8_t> config;
    for (unsigned shift = padded; shift; shift -= 8)
        config.append(static_cast<uint8_t>(bits >> (shift - 8)));
    return config;
}

// An AudioSpecificConfig (ISO 14496-3) as the fields of an ADTS header: the
// profile, sampling frequency index and channel configuration.
struct ADTSFields {
    unsigned profile { 1 };
    unsigned frequencyIndex { 4 };
    unsigned channelConfiguration { 2 };
};

static std::optional<ADTSFields> adtsFieldsFromAudioSpecificConfig(std::span<const uint8_t> config)
{
    if (config.size() < 2)
        return std::nullopt;
    uint32_t bits = (config[0] << 8) | config[1];
    unsigned objectType = bits >> 11;
    unsigned frequencyIndex = (bits >> 7) & 0xf;
    unsigned channels = (bits >> 3) & 0xf;
    // An explicit frequency, or HE-AAC's core: ADTS can name only the 13 table
    // rates and AAC LC (the decoder finds SBR and PS itself).
    if (frequencyIndex == 15 || objectType == 31 || !channels || channels > 7)
        return std::nullopt;
    if (objectType != 2 && objectType != 5 && objectType != 29)
        return std::nullopt;
    return ADTSFields { 1, frequencyIndex, channels };
}

static Vector<uint8_t> adtsFrame(const ADTSFields& fields, std::span<const uint8_t> payload)
{
    size_t length = payload.size() + 7;
    Vector<uint8_t> frame {
        0xff, 0xf1,
        static_cast<uint8_t>((fields.profile << 6) | (fields.frequencyIndex << 2) | (fields.channelConfiguration >> 2)),
        static_cast<uint8_t>(((fields.channelConfiguration & 3) << 6) | (length >> 11)),
        static_cast<uint8_t>(length >> 3),
        static_cast<uint8_t>(((length & 7) << 5) | 0x1f),
        0xfc,
    };
    frame.append(payload);
    return frame;
}

// The 19-byte identification header (RFC 7845) a decoder may be given.
static Vector<uint8_t> opusHead(unsigned channels, unsigned preSkip, unsigned sampleRate)
{
    return { 'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, static_cast<uint8_t>(channels),
        static_cast<uint8_t>(preSkip), static_cast<uint8_t>(preSkip >> 8),
        static_cast<uint8_t>(sampleRate), static_cast<uint8_t>(sampleRate >> 8), static_cast<uint8_t>(sampleRate >> 16), static_cast<uint8_t>(sampleRate >> 24),
        0, 0, 0 };
}

namespace {

class OpusAudioDecoderHaiku final : public AudioDecoder {
public:
    static RefPtr<OpusAudioDecoderHaiku> create(const AudioDecoder::Config& config, OutputCallback&& outputCallback)
    {
        if ((!isOpusSampleRate(config.sampleRate) && !isResampledOpusRate(config.sampleRate)) || !config.numberOfChannels || config.numberOfChannels > 2)
            return nullptr;
        int error = OPUS_OK;
        auto* decoder = opus_decoder_create(opusCodecRate(config.sampleRate), config.numberOfChannels, &error);
        if (!decoder || error != OPUS_OK)
            return nullptr;
        return adoptRef(*new OpusAudioDecoderHaiku(decoder, config, WTF::move(outputCallback)));
    }

    ~OpusAudioDecoderHaiku()
    {
        opus_decoder_destroy(m_decoder);
    }

private:
    OpusAudioDecoderHaiku(OpusDecoder* decoder, const AudioDecoder::Config& config, OutputCallback&& outputCallback)
        : m_decoder(decoder)
        , m_sampleRate(opusCodecRate(config.sampleRate))
        , m_channels(config.numberOfChannels)
        , m_outputCallback(WTF::move(outputCallback))
        , m_queue(WorkQueue::create("WebCodecs Opus decoder"_s))
    {
    }

    Ref<DecodePromise> decode(AudioEncodedData&& chunk) final
    {
        return invokeAsync(m_queue.get(), [protectedThis = Ref { *this }, chunk = WTF::move(chunk).isolatedCopy()] mutable {
            return protectedThis->decodeOnQueue(WTF::move(chunk));
        });
    }

    Ref<DecodePromise> decodeOnQueue(AudioEncodedData&& chunk)
    {
        if (m_isClosed)
            return DecodePromise::createAndReject("The decoder is closed"_s);
        // At most 120 ms a packet.
        constexpr int maximumFrames = 5760;
        Vector<float> pcm(maximumFrames * m_channels);
        auto data = chunk.data->span();
        int frames = opus_decode_float(m_decoder, data.data(), data.size(), pcm.mutableSpan().data(), maximumFrames, 0);
        if (frames < 0)
            return DecodePromise::createAndReject(makeString("Opus decoding failed: "_s, String::fromLatin1(opus_strerror(frames))));
        pcm.shrink(frames * m_channels);
        auto buffer = SharedBuffer::create(asBytes(pcm.span()));
        m_outputCallback(DecodedData { PlatformRawAudioDataHaiku::create(WTF::move(buffer), AudioSampleFormat::F32, m_sampleRate, chunk.timestamp, frames, m_channels) });
        return DecodePromise::createAndResolve();
    }

    Ref<GenericPromise> flush() final
    {
        return invokeAsync(m_queue.get(), [] { return GenericPromise::createAndResolve(); });
    }

    void reset() final
    {
        m_queue->dispatch([protectedThis = Ref { *this }] {
            opus_decoder_ctl(protectedThis->m_decoder, OPUS_RESET_STATE);
        });
    }

    void close() final { m_isClosed = true; }

    OpusDecoder* const m_decoder;
    const unsigned m_sampleRate;
    const unsigned m_channels;
    OutputCallback m_outputCallback;
    const Ref<WorkQueue> m_queue;
    std::atomic<bool> m_isClosed { false };
};

class FFmpegAudioDecoderHaiku final : public AudioDecoder {
public:
    static RefPtr<FFmpegAudioDecoderHaiku> create(const String& codec, const AudioDecoder::Config& config, OutputCallback&& outputCallback)
    {
        auto* name = ffmpegDecoderName(codec);
        auto* ffmpeg = name ? FFmpegAudio::load() : nullptr;
        auto* decoder = ffmpeg ? ffmpeg->findDecoderByName(name) : nullptr;
        if (!decoder || !config.sampleRate || !config.numberOfChannels || config.numberOfChannels > 8)
            return nullptr;
        std::optional<ADTSFields> adts;
        if (isAACCodec(codec) && !config.description.isEmpty()) {
            adts = adtsFieldsFromAudioSpecificConfig(config.description.span());
            if (!adts)
                return nullptr;
        }
        void* context = ffmpeg->allocContext(decoder);
        if (!context)
            return nullptr;
        if (needsExtradata(codec)) {
            // Freed with the context; FFmpeg's readers may look 64 bytes past the end.
            auto& description = config.description;
            if (description.isEmpty() || description.size() > 1 << 20 || !ffmpeg->contextExtradataOffset) {
                ffmpeg->freeContext(&context);
                return nullptr;
            }
            auto* extradata = static_cast<uint8_t*>(ffmpeg->mallocz(description.size() + 64));
            if (!extradata) {
                ffmpeg->freeContext(&context);
                return nullptr;
            }
            memcpy(extradata, description.span().data(), description.size());
            int size = description.size();
            auto* bytes = static_cast<uint8_t*>(context);
            memcpy(bytes + ffmpeg->contextExtradataOffset, &extradata, sizeof(extradata));
            memcpy(bytes + ffmpeg->contextExtradataOffset + sizeof(extradata), &size, sizeof(size));
        }
        if (ffmpeg->open(context, decoder, nullptr) < 0) {
            ffmpeg->freeContext(&context);
            return nullptr;
        }
        return adoptRef(*new FFmpegAudioDecoderHaiku(*ffmpeg, context, adts, config, WTF::move(outputCallback)));
    }

    ~FFmpegAudioDecoderHaiku()
    {
        m_ffmpeg.freeFrame(&m_frame);
        m_ffmpeg.freePacket(&m_packet);
        m_ffmpeg.freeContext(&m_context);
    }

private:
    FFmpegAudioDecoderHaiku(const FFmpegAudio& ffmpeg, void* context, std::optional<ADTSFields> adts, const AudioDecoder::Config& config, OutputCallback&& outputCallback)
        : m_ffmpeg(ffmpeg)
        , m_context(context)
        , m_packet(ffmpeg.allocPacket())
        , m_frame(ffmpeg.allocFrame())
        , m_adts(adts)
        , m_sampleRate(config.sampleRate)
        , m_channels(config.numberOfChannels)
        , m_outputCallback(WTF::move(outputCallback))
        , m_queue(WorkQueue::create("WebCodecs FFmpeg audio decoder"_s))
    {
    }

    Ref<DecodePromise> decode(AudioEncodedData&& chunk) final
    {
        return invokeAsync(m_queue.get(), [protectedThis = Ref { *this }, chunk = WTF::move(chunk).isolatedCopy()] mutable {
            return protectedThis->decodeOnQueue(WTF::move(chunk));
        });
    }

    Ref<DecodePromise> decodeOnQueue(AudioEncodedData&& chunk)
    {
        if (m_isClosed)
            return DecodePromise::createAndReject("The decoder is closed"_s);
        if (!m_packet || !m_frame)
            return DecodePromise::createAndReject("Out of memory"_s);
        auto data = chunk.data->span();
        Vector<uint8_t> framed;
        if (m_adts) {
            framed = adtsFrame(*m_adts, data);
            data = framed.span();
        }
        // The decoders give one block of samples a packet, in order.
        m_timestamps.append(chunk.timestamp);
        auto* packet = static_cast<AVPacketPrefix*>(m_packet);
        packet->data = const_cast<uint8_t*>(data.data());
        packet->size = data.size();
        int result = m_ffmpeg.sendPacket(m_context, m_packet);
        packet->data = nullptr;
        packet->size = 0;
        if (result < 0 && result != averrorEAGAIN)
            return DecodePromise::createAndReject(makeString("Audio decoding failed with error "_s, result));
        receive();
        return DecodePromise::createAndResolve();
    }

    void receive()
    {
        while (m_ffmpeg.receiveFrame(m_context, m_frame) >= 0) {
            auto* frame = static_cast<AVFramePrefix*>(m_frame);
            int64_t timestamp = m_timestamps.isEmpty() ? m_nextTimestamp : m_timestamps.takeFirst();
            if (RefPtr data = audioData(*frame, timestamp)) {
                m_nextTimestamp = timestamp + data->duration().value_or(0);
                m_outputCallback(DecodedData { data.releaseNonNull() });
            }
        }
    }

    RefPtr<PlatformRawAudioDataHaiku> audioData(const AVFramePrefix& frame, int64_t timestamp)
    {
        size_t samples = std::max(frame.sampleCount, 0);
        bool planar = frame.format >= sampleU8Planar;
        // A planar frame has one plane a channel; a packed one, the channels configured.
        size_t channels = m_channels;
        if (planar) {
            channels = 0;
            while (channels < 8 && frame.data[channels])
                ++channels;
        }
        if (!samples || !channels)
            return nullptr;
        size_t sampleSize = 0;
        AudioSampleFormat format;
        switch (frame.format) {
        case sampleU8: case sampleU8Planar: sampleSize = 1; format = planar ? AudioSampleFormat::U8Planar : AudioSampleFormat::U8; break;
        case sampleS16: case sampleS16Planar: sampleSize = 2; format = planar ? AudioSampleFormat::S16Planar : AudioSampleFormat::S16; break;
        case sampleS32: case sampleS32Planar: sampleSize = 4; format = planar ? AudioSampleFormat::S32Planar : AudioSampleFormat::S32; break;
        case sampleFloat: case sampleFloatPlanar: case sampleDouble: case sampleDoublePlanar:
            sampleSize = 4;
            format = planar ? AudioSampleFormat::F32Planar : AudioSampleFormat::F32;
            break;
        default:
            return nullptr;
        }
        bool isDouble = frame.format == sampleDouble || frame.format == sampleDoublePlanar;
        Vector<uint8_t> bytes(samples * channels * sampleSize);
        auto copyPlane = [&](const uint8_t* source, size_t values, size_t destinationOffset) {
            if (isDouble) {
                auto* doubles = reinterpret_cast<const double*>(source);
                for (size_t i = 0; i < values; ++i) {
                    float value = doubles[i];
                    memcpy(bytes.mutableSpan().data() + destinationOffset + i * 4, &value, 4);
                }
            } else
                memcpy(bytes.mutableSpan().data() + destinationOffset, source, values * sampleSize);
        };
        if (planar) {
            for (size_t channel = 0; channel < channels; ++channel)
                copyPlane(frame.data[channel], samples, channel * samples * sampleSize);
        } else
            copyPlane(frame.data[0], samples * channels, 0);
        return PlatformRawAudioDataHaiku::create(SharedBuffer::create(WTF::move(bytes)), format, m_sampleRate, timestamp, samples, channels);
    }

    Ref<GenericPromise> flush() final
    {
        return invokeAsync(m_queue.get(), [protectedThis = Ref { *this }] {
            // A null packet drains the decoder; flushing its buffers lets it
            // take packets again.
            protectedThis->m_ffmpeg.sendPacket(protectedThis->m_context, nullptr);
            protectedThis->receive();
            protectedThis->m_ffmpeg.flushBuffers(protectedThis->m_context);
            protectedThis->m_timestamps.clear();
            return GenericPromise::createAndResolve();
        });
    }

    void reset() final
    {
        m_queue->dispatch([protectedThis = Ref { *this }] {
            protectedThis->m_ffmpeg.flushBuffers(protectedThis->m_context);
            protectedThis->m_timestamps.clear();
        });
    }

    void close() final { m_isClosed = true; }

    const FFmpegAudio& m_ffmpeg;
    void* m_context;
    void* m_packet;
    void* m_frame;
    const std::optional<ADTSFields> m_adts;
    const unsigned m_sampleRate;
    const unsigned m_channels;
    OutputCallback m_outputCallback;
    const Ref<WorkQueue> m_queue;
    Deque<int64_t> m_timestamps;
    int64_t m_nextTimestamp { 0 };
    std::atomic<bool> m_isClosed { false };
};

class OpusAudioEncoderHaiku final : public AudioEncoder {
public:
    static RefPtr<OpusAudioEncoderHaiku> create(const AudioEncoder::Config& config, DescriptionCallback&& descriptionCallback, OutputCallback&& outputCallback)
    {
        if ((!isOpusSampleRate(config.sampleRate) && !isResampledOpusRate(config.sampleRate)) || !config.numberOfChannels || config.numberOfChannels > 2)
            return nullptr;
        auto opusConfig = config.opusConfig.value_or(OpusConfig { });
        if (opusConfig.isOggBitStream)
            return nullptr;
        // 2.5, 5, 10, 20, 40 or 60 ms a packet.
        static constexpr std::array durations { 2500, 5000, 10000, 20000, 40000, 60000 };
        if (std::ranges::find(durations, opusConfig.frameDuration) == durations.end())
            return nullptr;
        int error = OPUS_OK;
        unsigned codecRate = opusCodecRate(config.sampleRate);
        auto* encoder = opus_encoder_create(codecRate, config.numberOfChannels, OPUS_APPLICATION_AUDIO, &error);
        if (!encoder || error != OPUS_OK)
            return nullptr;
        opus_encoder_ctl(encoder, OPUS_SET_BITRATE(config.bitRate ? static_cast<opus_int32>(config.bitRate) : OPUS_AUTO));
        opus_encoder_ctl(encoder, OPUS_SET_VBR(config.bitRateMode == BitrateMode::Constant ? 0 : 1));
        if (opusConfig.complexity)
            opus_encoder_ctl(encoder, OPUS_SET_COMPLEXITY(static_cast<opus_int32>(std::min<size_t>(*opusConfig.complexity, 10))));
        opus_encoder_ctl(encoder, OPUS_SET_PACKET_LOSS_PERC(static_cast<opus_int32>(std::min<size_t>(opusConfig.packetlossperc, 100))));
        opus_encoder_ctl(encoder, OPUS_SET_INBAND_FEC(opusConfig.useinbandfec ? 1 : 0));
        opus_encoder_ctl(encoder, OPUS_SET_DTX(opusConfig.usedtx ? 1 : 0));
        size_t frameSize = codecRate * opusConfig.frameDuration / 1000000;
        return adoptRef(*new OpusAudioEncoderHaiku(encoder, config, frameSize, WTF::move(descriptionCallback), WTF::move(outputCallback)));
    }

    ~OpusAudioEncoderHaiku()
    {
        opus_encoder_destroy(m_encoder);
    }

private:
    OpusAudioEncoderHaiku(OpusEncoder* encoder, const AudioEncoder::Config& config, size_t frameSize, DescriptionCallback&& descriptionCallback, OutputCallback&& outputCallback)
        : m_encoder(encoder)
        , m_config(config)
        , m_frameSize(frameSize)
        , m_codecRate(opusCodecRate(config.sampleRate))
        , m_descriptionCallback(WTF::move(descriptionCallback))
        , m_outputCallback(WTF::move(outputCallback))
        , m_queue(WorkQueue::create("WebCodecs Opus encoder"_s))
    {
    }

    Ref<EncodePromise> encode(RawFrame&& frame) final
    {
        return invokeAsync(m_queue.get(), [protectedThis = Ref { *this }, frame = WTF::move(frame)] mutable {
            return protectedThis->encodeOnQueue(WTF::move(frame));
        });
    }

    Ref<EncodePromise> encodeOnQueue(RawFrame&& frame)
    {
        if (m_isClosed)
            return EncodePromise::createAndReject("The encoder is closed"_s);
        RefPtr audio = frame.frame;
        if (!audio || audio->numberOfChannels() != m_config.numberOfChannels || audio->sampleRate() != m_config.sampleRate)
            return EncodePromise::createAndReject("The audio does not match the encoder's channels and sample rate"_s);
        size_t frames = audio->numberOfFrames();
        size_t channels = m_config.numberOfChannels;
        // Times count from the first sample still waiting.
        if (m_pending.isEmpty() && m_input.isEmpty())
            m_pendingTimestamp = frame.timestamp;
        auto& destination = m_codecRate == m_config.sampleRate ? m_pending : m_input;
        size_t start = destination.size();
        destination.grow(start + frames * channels);
        audio->copyTo(asMutableByteSpan(destination.mutableSpan().subspan(start)), AudioSampleFormat::F32, 0, 0, frames, frames * channels);
        resampleInput(false);
        while (m_pending.size() >= m_frameSize * channels) {
            if (auto error = encodePacket())
                return EncodePromise::createAndReject(WTF::move(*error));
        }
        return EncodePromise::createAndResolve();
    }

    // The input in whole 10 ms pieces (padded with silence when finishing),
    // at the codec's rate.
    void resampleInput(bool finishing)
    {
        if (m_codecRate == m_config.sampleRate)
            return;
        size_t channels = m_config.numberOfChannels;
        size_t inputPiece = m_config.sampleRate / 100;
        size_t outputPiece = m_codecRate / 100;
        if (finishing && m_input.size() % (inputPiece * channels))
            m_input.grow(m_input.size() + inputPiece * channels - m_input.size() % (inputPiece * channels));
        if (!m_resampler)
            m_resampler = std::make_unique<webrtc::PushResampler<float>>(inputPiece, outputPiece, channels);
        size_t consumed = 0;
        while (m_input.size() - consumed >= inputPiece * channels) {
            size_t start = m_pending.size();
            m_pending.grow(start + outputPiece * channels);
            m_resampler->Resample(webrtc::InterleavedView<const float>(m_input.span().subspan(consumed).data(), inputPiece, channels),
                webrtc::InterleavedView<float>(m_pending.mutableSpan().subspan(start).data(), outputPiece, channels));
            consumed += inputPiece * channels;
        }
        if (consumed)
            m_input.removeAt(0, consumed);
    }

    std::optional<String> encodePacket()
    {
        size_t channels = m_config.numberOfChannels;
        Vector<uint8_t> packet(4000);
        int length = opus_encode_float(m_encoder, m_pending.span().data(), m_frameSize, packet.mutableSpan().data(), packet.size());
        if (length < 0)
            return makeString("Opus encoding failed: "_s, String::fromLatin1(opus_strerror(length)));
        packet.shrink(length);
        if (!m_hasDescribed) {
            m_hasDescribed = true;
            opus_int32 preSkip = 0;
            opus_encoder_ctl(m_encoder, OPUS_GET_LOOKAHEAD(&preSkip));
            ActiveConfiguration configuration;
            configuration.codec = "opus"_s;
            configuration.sampleRate = m_config.sampleRate;
            configuration.numberOfChannels = channels;
            if (m_config.bitRate)
                configuration.bitrate = m_config.bitRate;
            configuration.description = opusHead(channels, preSkip, m_config.sampleRate);
            m_descriptionCallback(WTF::move(configuration));
        }
        uint64_t duration = m_frameSize * 1000000 / m_codecRate;
        m_outputCallback({ WTF::move(packet), true, m_pendingTimestamp, duration });
        m_pending.removeAt(0, m_frameSize * channels);
        m_pendingTimestamp += duration;
        return std::nullopt;
    }

    Ref<GenericPromise> flush() final
    {
        return invokeAsync(m_queue.get(), [protectedThis = Ref { *this }] {
            // The rest, padded with silence to a whole packet.
            protectedThis->resampleInput(true);
            auto& pending = protectedThis->m_pending;
            while (pending.size() >= protectedThis->m_frameSize * protectedThis->m_config.numberOfChannels && !protectedThis->m_isClosed)
                protectedThis->encodePacket();
            if (!pending.isEmpty() && !protectedThis->m_isClosed) {
                pending.grow(protectedThis->m_frameSize * protectedThis->m_config.numberOfChannels);
                protectedThis->encodePacket();
            }
            pending.clear();
            return GenericPromise::createAndResolve();
        });
    }

    void reset() final
    {
        m_queue->dispatch([protectedThis = Ref { *this }] {
            protectedThis->m_pending.clear();
            protectedThis->m_input.clear();
            protectedThis->m_resampler = nullptr;
            opus_encoder_ctl(protectedThis->m_encoder, OPUS_RESET_STATE);
        });
    }

    void close() final { m_isClosed = true; }

    OpusEncoder* const m_encoder;
    const AudioEncoder::Config m_config;
    const size_t m_frameSize;
    // libopus's rate: the configured one, or 48 kHz with the input resampled.
    const unsigned m_codecRate;
    DescriptionCallback m_descriptionCallback;
    OutputCallback m_outputCallback;
    const Ref<WorkQueue> m_queue;
    Vector<float> m_pending;
    Vector<float> m_input;
    std::unique_ptr<webrtc::PushResampler<float>> m_resampler;
    int64_t m_pendingTimestamp { 0 };
    bool m_hasDescribed { false };
    std::atomic<bool> m_isClosed { false };
};

// PCM chunks as AudioData in the nearest sample format: 24-bit as 32-bit,
// A-law and mu-law expanded to 16-bit.
class PCMAudioDecoderHaiku final : public AudioDecoder {
public:
    static RefPtr<PCMAudioDecoderHaiku> create(PCMCodec codec, const AudioDecoder::Config& config, OutputCallback&& outputCallback)
    {
        if (!config.sampleRate || !config.numberOfChannels || config.numberOfChannels > 32)
            return nullptr;
        return adoptRef(*new PCMAudioDecoderHaiku(codec, config, WTF::move(outputCallback)));
    }

private:
    PCMAudioDecoderHaiku(PCMCodec codec, const AudioDecoder::Config& config, OutputCallback&& outputCallback)
        : m_codec(codec)
        , m_sampleRate(config.sampleRate)
        , m_channels(config.numberOfChannels)
        , m_outputCallback(WTF::move(outputCallback))
        , m_queue(WorkQueue::create("WebCodecs PCM decoder"_s))
    {
    }

    Ref<DecodePromise> decode(AudioEncodedData&& chunk) final
    {
        return invokeAsync(m_queue.get(), [protectedThis = Ref { *this }, chunk = WTF::move(chunk).isolatedCopy()] mutable {
            return protectedThis->decodeOnQueue(WTF::move(chunk));
        });
    }

    Ref<DecodePromise> decodeOnQueue(AudioEncodedData&& chunk)
    {
        if (m_isClosed)
            return DecodePromise::createAndReject("The decoder is closed"_s);
        auto data = chunk.data->span();
        size_t frameSize = pcmSampleSize(m_codec) * m_channels;
        if (data.size() % frameSize)
            return DecodePromise::createAndReject("The chunk does not hold whole frames"_s);
        size_t frames = data.size() / frameSize;
        size_t samples = frames * m_channels;
        if (!frames)
            return DecodePromise::createAndResolve();
        Vector<uint8_t> bytes;
        AudioSampleFormat format;
        switch (m_codec) {
        case PCMCodec::U8: format = AudioSampleFormat::U8; bytes = data; break;
        case PCMCodec::S16: format = AudioSampleFormat::S16; bytes = data; break;
        case PCMCodec::S32: format = AudioSampleFormat::S32; bytes = data; break;
        case PCMCodec::F32: format = AudioSampleFormat::F32; bytes = data; break;
        case PCMCodec::S24:
            format = AudioSampleFormat::S32;
            bytes.grow(samples * 4);
            for (size_t i = 0; i < samples; ++i) {
                int32_t value = static_cast<int32_t>((data[i * 3] << 8) | (data[i * 3 + 1] << 16) | (static_cast<uint32_t>(data[i * 3 + 2]) << 24));
                memcpy(bytes.mutableSpan().data() + i * 4, &value, 4);
            }
            break;
        case PCMCodec::ALaw:
        case PCMCodec::MuLaw:
            format = AudioSampleFormat::S16;
            bytes.grow(samples * 2);
            for (size_t i = 0; i < samples; ++i) {
                int16_t value = m_codec == PCMCodec::ALaw ? aLawToLinear(data[i]) : muLawToLinear(data[i]);
                memcpy(bytes.mutableSpan().data() + i * 2, &value, 2);
            }
            break;
        }
        m_outputCallback(DecodedData { PlatformRawAudioDataHaiku::create(SharedBuffer::create(WTF::move(bytes)), format, m_sampleRate, chunk.timestamp, frames, m_channels) });
        return DecodePromise::createAndResolve();
    }

    Ref<GenericPromise> flush() final
    {
        return invokeAsync(m_queue.get(), [] { return GenericPromise::createAndResolve(); });
    }

    void reset() final { }
    void close() final { m_isClosed = true; }

    const PCMCodec m_codec;
    const unsigned m_sampleRate;
    const unsigned m_channels;
    OutputCallback m_outputCallback;
    const Ref<WorkQueue> m_queue;
    std::atomic<bool> m_isClosed { false };
};

// AudioData as PCM chunks, one a frame of input.
class PCMAudioEncoderHaiku final : public AudioEncoder {
public:
    static RefPtr<PCMAudioEncoderHaiku> create(PCMCodec codec, const String& codecName, const AudioEncoder::Config& config, DescriptionCallback&& descriptionCallback, OutputCallback&& outputCallback)
    {
        if (!config.sampleRate || !config.numberOfChannels || config.numberOfChannels > 32)
            return nullptr;
        return adoptRef(*new PCMAudioEncoderHaiku(codec, codecName, config, WTF::move(descriptionCallback), WTF::move(outputCallback)));
    }

private:
    PCMAudioEncoderHaiku(PCMCodec codec, const String& codecName, const AudioEncoder::Config& config, DescriptionCallback&& descriptionCallback, OutputCallback&& outputCallback)
        : m_codec(codec)
        , m_codecName(codecName.isolatedCopy())
        , m_config(config)
        , m_descriptionCallback(WTF::move(descriptionCallback))
        , m_outputCallback(WTF::move(outputCallback))
        , m_queue(WorkQueue::create("WebCodecs PCM encoder"_s))
    {
    }

    Ref<EncodePromise> encode(RawFrame&& frame) final
    {
        return invokeAsync(m_queue.get(), [protectedThis = Ref { *this }, frame = WTF::move(frame)] mutable {
            return protectedThis->encodeOnQueue(WTF::move(frame));
        });
    }

    Ref<EncodePromise> encodeOnQueue(RawFrame&& frame)
    {
        if (m_isClosed)
            return EncodePromise::createAndReject("The encoder is closed"_s);
        RefPtr audio = frame.frame;
        if (!audio || audio->numberOfChannels() != m_config.numberOfChannels || audio->sampleRate() != m_config.sampleRate)
            return EncodePromise::createAndReject("The audio does not match the encoder's channels and sample rate"_s);
        size_t frames = audio->numberOfFrames();
        size_t samples = frames * m_config.numberOfChannels;
        Vector<uint8_t> data;
        auto copy = [&](AudioSampleFormat format, size_t size) {
            data.grow(samples * size);
            audio->copyTo(data.mutableSpan(), format, 0, 0, frames, samples);
        };
        switch (m_codec) {
        case PCMCodec::U8: copy(AudioSampleFormat::U8, 1); break;
        case PCMCodec::S16: copy(AudioSampleFormat::S16, 2); break;
        case PCMCodec::S32: copy(AudioSampleFormat::S32, 4); break;
        case PCMCodec::F32: copy(AudioSampleFormat::F32, 4); break;
        case PCMCodec::S24: {
            Vector<int32_t> wide(samples);
            audio->copyTo(asMutableByteSpan(wide.mutableSpan()), AudioSampleFormat::S32, 0, 0, frames, samples);
            data.grow(samples * 3);
            for (size_t i = 0; i < samples; ++i) {
                uint32_t value = static_cast<uint32_t>(wide[i]);
                data[i * 3] = value >> 8;
                data[i * 3 + 1] = value >> 16;
                data[i * 3 + 2] = value >> 24;
            }
            break;
        }
        case PCMCodec::ALaw:
        case PCMCodec::MuLaw: {
            Vector<int16_t> linear(samples);
            audio->copyTo(asMutableByteSpan(linear.mutableSpan()), AudioSampleFormat::S16, 0, 0, frames, samples);
            data.grow(samples);
            for (size_t i = 0; i < samples; ++i)
                data[i] = m_codec == PCMCodec::ALaw ? linearToALaw(linear[i]) : linearToMuLaw(linear[i]);
            break;
        }
        }
        if (!m_hasDescribed) {
            m_hasDescribed = true;
            ActiveConfiguration configuration;
            configuration.codec = m_codecName;
            configuration.sampleRate = m_config.sampleRate;
            configuration.numberOfChannels = m_config.numberOfChannels;
            m_descriptionCallback(WTF::move(configuration));
        }
        uint64_t duration = frames * 1000000 / m_config.sampleRate;
        m_outputCallback({ WTF::move(data), true, frame.timestamp, duration });
        return EncodePromise::createAndResolve();
    }

    Ref<GenericPromise> flush() final
    {
        return invokeAsync(m_queue.get(), [] { return GenericPromise::createAndResolve(); });
    }

    void reset() final { }
    void close() final { m_isClosed = true; }

    const PCMCodec m_codec;
    const String m_codecName;
    const AudioEncoder::Config m_config;
    DescriptionCallback m_descriptionCallback;
    OutputCallback m_outputCallback;
    const Ref<WorkQueue> m_queue;
    bool m_hasDescribed { false };
    std::atomic<bool> m_isClosed { false };
};

class FFmpegAudioEncoderHaiku final : public AudioEncoder {
public:
    static RefPtr<FFmpegAudioEncoderHaiku> create(const String& codec, const AudioEncoder::Config& config, DescriptionCallback&& descriptionCallback, OutputCallback&& outputCallback)
    {
        auto* name = ffmpegEncoderName(codec);
        auto* ffmpeg = name ? FFmpegAudio::load() : nullptr;
        if (!ffmpeg || !ffmpeg->canEncode || !config.sampleRate || !config.numberOfChannels || config.numberOfChannels > 8)
            return nullptr;
        bool isAAC = isAACCodec(codec);
        // Their descriptions come from the encoder's extradata.
        if (needsExtradata(codec) && !ffmpeg->contextExtradataOffset)
            return nullptr;
        // ADTS headers can name only the table's rates and up to 7 channels.
        if (isAAC && config.isAacADTS.value_or(false) && (aacFrequencyIndex(config.sampleRate) == 15 || config.numberOfChannels > 7))
            return nullptr;
        // HE-AAC v2 (parametric stereo) is stereo only.
        if (codec == "mp4a.40.29"_s && config.numberOfChannels != 2)
            return nullptr;
        RefPtr encoder = adoptRef(*new FFmpegAudioEncoderHaiku(*ffmpeg, name, codec, isAAC, config, WTF::move(descriptionCallback), WTF::move(outputCallback)));
        if (!encoder->openContext())
            return nullptr;
        return encoder;
    }

    ~FFmpegAudioEncoderHaiku()
    {
        m_ffmpeg.freeFrame(&m_frame);
        m_ffmpeg.freePacket(&m_packet);
        m_ffmpeg.freeContext(&m_context);
    }

private:
    FFmpegAudioEncoderHaiku(const FFmpegAudio& ffmpeg, const char* name, const String& codec, bool isAAC, const AudioEncoder::Config& config, DescriptionCallback&& descriptionCallback, OutputCallback&& outputCallback)
        : m_ffmpeg(ffmpeg)
        , m_name(name)
        , m_codec(codec == "mp4a.40.02"_s ? "mp4a.40.2"_s : codec == "mp4a.40.05"_s ? "mp4a.40.5"_s : codec.isolatedCopy())
        , m_isAAC(isAAC)
        , m_isFLAC(codec == "flac"_s)
        , m_isFDK(!strcmp(name, "libfdk_aac"))
        , m_isADTS(isAAC && config.isAacADTS.value_or(false))
        , m_config(config)
        , m_packet(ffmpeg.allocPacket())
        , m_frame(ffmpeg.allocFrame())
        , m_descriptionCallback(WTF::move(descriptionCallback))
        , m_outputCallback(WTF::move(outputCallback))
        , m_queue(WorkQueue::create("WebCodecs FFmpeg audio encoder"_s))
    {
    }

    // A context for the configuration: planar float samples (FLAC: 16-bit
    // interleaved, the only kind it takes besides 32-bit), the default
    // channel layout for the channel count.
    bool openContext()
    {
        m_ffmpeg.freeContext(&m_context);
        auto* encoder = m_ffmpeg.findEncoderByName(m_name);
        if (!encoder || !m_packet || !m_frame || !(m_context = m_ffmpeg.allocContext(encoder)))
            return false;
        alignas(8) std::array<uint8_t, 64> layout { };
        m_ffmpeg.defaultChannelLayout(layout.data(), m_config.numberOfChannels);
        int sampleFormat = isPackedS16() ? sampleS16 : sampleFloatPlanar;
        memcpy(static_cast<uint8_t*>(m_context) + m_ffmpeg.contextSampleFormatOffset, &sampleFormat, sizeof(sampleFormat));
        bool configured = m_ffmpeg.setOptionInt(m_context, "ar", m_config.sampleRate, 0) >= 0
            && m_ffmpeg.setOptionChannelLayout(m_context, "ch_layout", layout.data(), 0) >= 0
            && (!m_config.bitRate || m_isFLAC || m_ffmpeg.setOptionInt(m_context, "b", m_config.bitRate, 0) >= 0)
            && (!m_isFLAC || !m_config.flacConfig || m_ffmpeg.setOptionInt(m_context, "compression_level", std::min<size_t>(m_config.flacConfig->compressLevel, 12), 0) >= 0)
            // FDK: the HE profile (FF_PROFILE_AAC_HE, _HE_V2); raw frames with
            // the AudioSpecificConfig as extradata, or its own ADTS frames.
            && (!m_isFDK || m_ffmpeg.setOptionInt(m_context, "profile", m_codec == "mp4a.40.29"_s ? 28 : 4, 0) >= 0)
            && (!m_isFDK || m_isADTS || m_ffmpeg.setOption(m_context, "flags", "+global_header", 0) >= 0);
        m_ffmpeg.uninitChannelLayout(layout.data());
        int64_t frameSize = 0;
        if (!configured || m_ffmpeg.open(m_context, encoder, nullptr) < 0
            || m_ffmpeg.getOptionInt(m_context, "frame_size", 0, &frameSize) < 0 || frameSize <= 0 || frameSize > 65536) {
            m_ffmpeg.freeContext(&m_context);
            return false;
        }
        m_frameSize = frameSize;
        m_samplesSent = 0;
        return true;
    }

    Ref<EncodePromise> encode(RawFrame&& frame) final
    {
        return invokeAsync(m_queue.get(), [protectedThis = Ref { *this }, frame = WTF::move(frame)] mutable {
            return protectedThis->encodeOnQueue(WTF::move(frame));
        });
    }

    Ref<EncodePromise> encodeOnQueue(RawFrame&& frame)
    {
        if (m_isClosed)
            return EncodePromise::createAndReject("The encoder is closed"_s);
        if (!m_context && !openContext())
            return EncodePromise::createAndReject("The encoder could not be started again"_s);
        RefPtr audio = frame.frame;
        if (!audio || audio->numberOfChannels() != m_config.numberOfChannels || audio->sampleRate() != m_config.sampleRate)
            return EncodePromise::createAndReject("The audio does not match the encoder's channels and sample rate"_s);
        size_t frames = audio->numberOfFrames();
        size_t channels = m_config.numberOfChannels;
        if (!m_hasTimestamp) {
            m_hasTimestamp = true;
            m_firstTimestamp = frame.timestamp;
        }
        size_t start = m_pending.size();
        m_pending.grow(start + frames * channels);
        audio->copyTo(asMutableByteSpan(m_pending.mutableSpan().subspan(start)), AudioSampleFormat::F32, 0, 0, frames, frames * channels);
        while (m_pending.size() >= m_frameSize * channels) {
            if (auto error = sendFrame(m_frameSize))
                return EncodePromise::createAndReject(WTF::move(*error));
        }
        return EncodePromise::createAndResolve();
    }

    // The first samples waiting, as one frame (shorter only when finishing).
    std::optional<String> sendFrame(size_t samples)
    {
        size_t channels = m_config.numberOfChannels;
        auto* frame = static_cast<AVFramePrefix*>(m_frame);
        auto* bytes = static_cast<uint8_t*>(m_frame);
        m_ffmpeg.unrefFrame(m_frame);
        frame->sampleCount = samples;
        frame->format = isPackedS16() ? sampleS16 : sampleFloatPlanar;
        m_ffmpeg.defaultChannelLayout(bytes + m_ffmpeg.frameChannelLayoutOffset, channels);
        int sampleRate = m_config.sampleRate;
        memcpy(bytes + m_ffmpeg.frameSampleRateOffset, &sampleRate, sizeof(sampleRate));
        if (m_ffmpeg.frameGetBuffer(m_frame, 0) < 0)
            return "Out of memory"_s;
        if (isPackedS16()) {
            auto* packed = reinterpret_cast<int16_t*>(frame->data[0]);
            for (size_t i = 0; i < samples * channels; ++i)
                packed[i] = static_cast<int16_t>(std::lround(std::clamp(m_pending[i], -1.0f, 1.0f) * 32767));
        } else {
            for (size_t channel = 0; channel < channels; ++channel) {
                auto* plane = reinterpret_cast<float*>(frame->data[channel]);
                for (size_t i = 0; i < samples; ++i)
                    plane[i] = m_pending[i * channels + channel];
            }
        }
        // pts, in samples (the encoder's time base): the same offset in FFmpeg 6 and 8.
        int64_t pts = m_samplesSent;
        memcpy(bytes + 136, &pts, sizeof(pts));
        int result = m_ffmpeg.sendFrame(m_context, m_frame);
        m_ffmpeg.unrefFrame(m_frame);
        if (result < 0)
            return makeString("Audio encoding failed with error "_s, result);
        m_samplesSent += samples;
        m_pending.removeAt(0, std::min(m_pending.size(), samples * channels));
        receivePackets();
        return std::nullopt;
    }

    void receivePackets()
    {
        while (m_ffmpeg.receivePacket(m_context, m_packet) >= 0) {
            auto* packet = static_cast<AVPacketPrefix*>(m_packet);
            Vector<uint8_t> data(std::span<const uint8_t> { packet->data, static_cast<size_t>(std::max(packet->size, 0)) });
            int64_t pts = std::max<int64_t>(packet->pts, 0);
            m_ffmpeg.unrefPacket(m_packet);
            if (data.isEmpty())
                continue;
            describeIfNeeded();
            if (m_isADTS && !m_isFDK) {
                ADTSFields fields { 1, aacFrequencyIndex(m_config.sampleRate), static_cast<unsigned>(m_config.numberOfChannels) };
                data = adtsFrame(fields, data.span());
            }
            int64_t timestamp = m_firstTimestamp + pts * 1000000 / static_cast<int64_t>(m_config.sampleRate);
            uint64_t duration = m_frameSize * 1000000 / m_config.sampleRate;
            m_outputCallback({ WTF::move(data), true, timestamp, duration });
        }
    }

    void describeIfNeeded()
    {
        if (m_hasDescribed)
            return;
        m_hasDescribed = true;
        ActiveConfiguration configuration;
        configuration.codec = m_codec;
        configuration.sampleRate = m_config.sampleRate;
        configuration.numberOfChannels = m_config.numberOfChannels;
        if (m_config.bitRate)
            configuration.bitrate = m_config.bitRate;
        if (m_isAAC && !m_isADTS && !m_isFDK)
            configuration.description = aacAudioSpecificConfig(m_config.sampleRate, m_config.numberOfChannels);
        else if (m_ffmpeg.contextExtradataOffset && m_context && (!m_isAAC || (m_isFDK && !m_isADTS))) {
            // The encoder's headers: Vorbis's are already Xiph-laced, FLAC's
            // is the STREAMINFO block, which the description gives as a
            // native FLAC stream's start ("fLaC", the last block's header).
            uint8_t* extradata = nullptr;
            int size = 0;
            auto* bytes = static_cast<uint8_t*>(m_context);
            memcpy(&extradata, bytes + m_ffmpeg.contextExtradataOffset, sizeof(extradata));
            memcpy(&size, bytes + m_ffmpeg.contextExtradataOffset + sizeof(extradata), sizeof(size));
            if (extradata && size > 0) {
                std::span<const uint8_t> headers { extradata, static_cast<size_t>(size) };
                if (m_isFLAC && size == 34)
                    configuration.description = Vector<uint8_t> { 'f', 'L', 'a', 'C', 0x80, 0, 0, 34 };
                if (!m_isFLAC || size == 34) {
                    configuration.description = configuration.description.value_or(Vector<uint8_t> { });
                    configuration.description->append(headers);
                }
            }
        }
        m_descriptionCallback(WTF::move(configuration));
    }

    Ref<GenericPromise> flush() final
    {
        return invokeAsync(m_queue.get(), [protectedThis = Ref { *this }] {
            // The rest as a short last frame, then the encoder drained: it
            // takes no more frames, so the next encode starts a new context.
            auto& encoder = protectedThis.get();
            if (encoder.m_context && !encoder.m_isClosed) {
                size_t channels = encoder.m_config.numberOfChannels;
                if (!encoder.m_pending.isEmpty())
                    encoder.sendFrame(encoder.m_pending.size() / channels);
                encoder.m_ffmpeg.sendFrame(encoder.m_context, nullptr);
                encoder.receivePackets();
                encoder.m_ffmpeg.freeContext(&encoder.m_context);
            }
            encoder.m_pending.clear();
            encoder.m_hasTimestamp = false;
            return GenericPromise::createAndResolve();
        });
    }

    void reset() final
    {
        m_queue->dispatch([protectedThis = Ref { *this }] {
            protectedThis->m_pending.clear();
            protectedThis->m_hasTimestamp = false;
            protectedThis->m_ffmpeg.freeContext(&protectedThis->m_context);
        });
    }

    void close() final { m_isClosed = true; }

    const FFmpegAudio& m_ffmpeg;
    const char* const m_name;
    const String m_codec;
    // FLAC's and FDK's samples are 16-bit interleaved.
    bool isPackedS16() const { return m_isFLAC || m_isFDK; }

    const bool m_isAAC;
    const bool m_isFLAC;
    const bool m_isFDK;
    const bool m_isADTS;
    const AudioEncoder::Config m_config;
    void* m_context { nullptr };
    void* m_packet;
    void* m_frame;
    size_t m_frameSize { 0 };
    int64_t m_samplesSent { 0 };
    DescriptionCallback m_descriptionCallback;
    OutputCallback m_outputCallback;
    const Ref<WorkQueue> m_queue;
    Vector<float> m_pending;
    int64_t m_firstTimestamp { 0 };
    bool m_hasTimestamp { false };
    bool m_hasDescribed { false };
    std::atomic<bool> m_isClosed { false };
};

} // namespace

Ref<AudioDecoder::CreatePromise> createWebCodecsAudioDecoderHaiku(const String& codec, const AudioDecoder::Config& config, AudioDecoder::OutputCallback&& outputCallback)
{
    RefPtr<AudioDecoder> decoder;
    if (codec == "opus"_s)
        decoder = OpusAudioDecoderHaiku::create(config, WTF::move(outputCallback));
    else if (auto pcm = pcmCodec(codec))
        decoder = PCMAudioDecoderHaiku::create(*pcm, config, WTF::move(outputCallback));
    else
        decoder = FFmpegAudioDecoderHaiku::create(codec, config, WTF::move(outputCallback));
    if (!decoder)
        return AudioDecoder::CreatePromise::createAndReject("Not supported"_s);
    return AudioDecoder::CreatePromise::createAndResolve(decoder.releaseNonNull());
}

Ref<AudioEncoder::CreatePromise> createWebCodecsAudioEncoderHaiku(const String& codec, const AudioEncoder::Config& config, AudioEncoder::DescriptionCallback&& descriptionCallback, AudioEncoder::OutputCallback&& outputCallback)
{
    RefPtr<AudioEncoder> encoder;
    if (codec == "opus"_s)
        encoder = OpusAudioEncoderHaiku::create(config, WTF::move(descriptionCallback), WTF::move(outputCallback));
    else if (auto pcm = pcmCodec(codec))
        encoder = PCMAudioEncoderHaiku::create(*pcm, codec, config, WTF::move(descriptionCallback), WTF::move(outputCallback));
    else
        encoder = FFmpegAudioEncoderHaiku::create(codec, config, WTF::move(descriptionCallback), WTF::move(outputCallback));
    if (!encoder)
        return AudioEncoder::CreatePromise::createAndReject("Not supported"_s);
    return AudioEncoder::CreatePromise::createAndResolve(encoder.releaseNonNull());
}

} // namespace WebCore

#endif // ENABLE(WEB_CODECS) && PLATFORM(HAIKU) && USE(LIBWEBRTC)
