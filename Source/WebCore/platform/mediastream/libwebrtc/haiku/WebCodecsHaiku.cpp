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
#include "WebCodecsHaiku.h"

#if ENABLE(WEB_CODECS) && USE(LIBWEBRTC) && PLATFORM(HAIKU)

#include "LibWebRTCH264DecoderHaiku.h"
#include "LibWebRTCHaiku.h"
#include "Logging.h"
#include "MediaDecoderSelectionHaiku.h"
#include "VideoFrameHaiku.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <wtf/Condition.h>
#include <wtf/Deque.h>
#include <wtf/HashMap.h>
#include <wtf/Lock.h>
#include <wtf/Scope.h>
#include <wtf/Threading.h>
#include <wtf/WorkQueue.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringToIntegerConversion.h>

WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <webrtc/api/environment/environment_factory.h>
#include <webrtc/api/video/encoded_image.h>
#include <webrtc/api/video/video_frame.h>
#include <webrtc/api/video_codecs/sdp_video_format.h>
#include <webrtc/api/video_codecs/video_decoder.h>
#include <webrtc/api/video_codecs/video_decoder_factory.h>
#include <webrtc/api/video_codecs/video_encoder.h>
#include <webrtc/api/video_codecs/video_encoder_factory.h>
#include <webrtc/modules/video_coding/include/video_error_codes.h>
#include <webrtc/rtc_base/cpu_info.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END

namespace WebCore {

// The libwebrtc format of a WebCodecs codec string, if it is one we have.
static std::optional<webrtc::SdpVideoFormat> sdpFormatForCodec(const String& codec)
{
    if (codec == "vp8"_s)
        return webrtc::SdpVideoFormat("VP8");
    if (codec.startsWith("vp09.00"_s))
        return webrtc::SdpVideoFormat("VP9", { { "profile-id", "0" } });
    if (codec.startsWith("vp09.02"_s))
        return webrtc::SdpVideoFormat("VP9", { { "profile-id", "2" } });
    // avc1.PPCCLL: profile, constraints and level, in hexadecimal.
    if ((codec.startsWith("avc1."_s) || codec.startsWith("avc3."_s)) && codec.length() == 11) {
        auto profileLevel = codec.substring(5).convertToASCIILowercase();
        if (!parseInteger<uint32_t>(profileLevel, 16))
            return std::nullopt;
        return webrtc::SdpVideoFormat("H264", {
            { "profile-level-id", makeUTF8CString(profileLevel).toStdString() },
            { "packetization-mode", "1" },
            { "level-asymmetry-allowed", "1" },
        });
    }
    // Decoded through FFmpeg (dav1d, its HEVC decoder) only: WebRTC is not offered them.
    if (codec.startsWith("av01."_s))
        return webrtc::SdpVideoFormat("AV1");
    if (codec.startsWith("hev1."_s) || codec.startsWith("hvc1."_s))
        return webrtc::SdpVideoFormat("H265");
    return std::nullopt;
}

// The colour space of I420 pictures converted from Haiku's RGB frames
// (webRTCBufferFromVideoFrame), as WebRTC's outgoing pictures are tagged.
static PlatformVideoColorSpace rec601ColorSpace()
{
    return { PlatformVideoColorPrimaries::Smpte170m, PlatformVideoTransferCharacteristics::Smpte170m, PlatformVideoMatrixCoefficients::Smpte170m, false };
}

static bool isH264(const webrtc::SdpVideoFormat& format)
{
    return format.name == "H264";
}

static bool isH265(const webrtc::SdpVideoFormat& format)
{
    return format.name == "H265";
}

static const std::array<uint8_t, 4> startCode { 0, 0, 0, 1 };

// An avcC record (ISO 14496-15): the NAL length size and the parameter sets.
struct AVCConfiguration {
    unsigned lengthSize { 4 };
    Vector<uint8_t> parameterSets; // Annex B
};

static std::optional<AVCConfiguration> parseAVCConfiguration(std::span<const uint8_t> record)
{
    if (record.size() < 7 || record[0] != 1)
        return std::nullopt;
    AVCConfiguration configuration;
    configuration.lengthSize = (record[4] & 3) + 1;
    size_t offset = 5;
    for (int list = 0; list < 2; ++list) {
        if (offset >= record.size())
            return std::nullopt;
        unsigned count = list ? record[offset] : record[offset] & 0x1f;
        ++offset;
        for (unsigned i = 0; i < count; ++i) {
            if (offset + 2 > record.size())
                return std::nullopt;
            size_t length = (record[offset] << 8) | record[offset + 1];
            offset += 2;
            if (offset + length > record.size())
                return std::nullopt;
            configuration.parameterSets.append(std::span { startCode });
            configuration.parameterSets.append(record.subspan(offset, length));
            offset += length;
        }
    }
    return configuration;
}

// An hvcC record (ISO 14496-15): the NAL length size and the parameter sets
// (VPS, SPS, PPS and SEI arrays), as AVCConfiguration holds them.
static std::optional<AVCConfiguration> parseHEVCConfiguration(std::span<const uint8_t> record)
{
    if (record.size() < 23 || record[0] != 1)
        return std::nullopt;
    AVCConfiguration configuration;
    configuration.lengthSize = (record[21] & 3) + 1;
    unsigned arrays = record[22];
    size_t offset = 23;
    for (unsigned array = 0; array < arrays; ++array) {
        if (offset + 3 > record.size())
            return std::nullopt;
        unsigned count = (record[offset + 1] << 8) | record[offset + 2];
        offset += 3;
        for (unsigned i = 0; i < count; ++i) {
            if (offset + 2 > record.size())
                return std::nullopt;
            size_t length = (record[offset] << 8) | record[offset + 1];
            offset += 2;
            if (offset + length > record.size())
                return std::nullopt;
            configuration.parameterSets.append(std::span { startCode });
            configuration.parameterSets.append(record.subspan(offset, length));
            offset += length;
        }
    }
    return configuration;
}

// Length-prefixed NAL units (WebCodecs' "avc" format, and HEVC's) as Annex B.
static std::optional<Vector<uint8_t>> annexBFromAVC(std::span<const uint8_t> data, const AVCConfiguration& configuration, bool keyFrame)
{
    Vector<uint8_t> result;
    if (keyFrame)
        result.append(configuration.parameterSets.span());
    size_t offset = 0;
    while (offset < data.size()) {
        if (offset + configuration.lengthSize > data.size())
            return std::nullopt;
        size_t length = 0;
        for (unsigned i = 0; i < configuration.lengthSize; ++i)
            length = (length << 8) | data[offset + i];
        offset += configuration.lengthSize;
        if (!length || offset + length > data.size())
            return std::nullopt;
        result.append(std::span { startCode });
        result.append(data.subspan(offset, length));
        offset += length;
    }
    return result;
}

// The NAL units of an Annex B stream.
static Vector<std::span<const uint8_t>> annexBUnits(std::span<const uint8_t> data)
{
    Vector<std::span<const uint8_t>> units;
    size_t start = std::numeric_limits<size_t>::max();
    for (size_t i = 0; i + 2 < data.size(); ++i) {
        if (data[i] || data[i + 1] || data[i + 2] != 1)
            continue;
        if (start != std::numeric_limits<size_t>::max()) {
            size_t end = i;
            if (end > start && !data[end - 1])
                --end;
            units.append(data.subspan(start, end - start));
        }
        start = i + 3;
        i += 2;
    }
    if (start < data.size())
        units.append(data.subspan(start));
    return units;
}

// Decoding.

namespace {

class InternalDecoderHaiku final : public ThreadSafeRefCounted<InternalDecoderHaiku>, public webrtc::DecodedImageCallback {
public:
    static RefPtr<InternalDecoderHaiku> create(const webrtc::SdpVideoFormat& format, const VideoDecoder::Config& config, VideoDecoder::OutputCallback&& outputCallback)
    {
        std::optional<AVCConfiguration> avc;
        if ((isH264(format) || isH265(format)) && !config.description.isEmpty()) {
            avc = isH264(format) ? parseAVCConfiguration(config.description.span()) : parseHEVCConfiguration(config.description.span());
            if (!avc)
                return nullptr;
        }
        auto factory = createVideoDecoderFactoryHaiku();
        auto decoder = factory ? factory->Create(webrtc::EnvironmentFactory().Create(), format) : nullptr;
        if (!decoder)
            return nullptr;
        webrtc::VideoDecoder::Settings settings;
        settings.set_number_of_cores(webrtc::cpu_info::DetectNumberOfCores());
        if (config.width && config.height)
            settings.set_max_render_resolution({ static_cast<int>(config.width), static_cast<int>(config.height) });
        if (!decoder->Configure(settings))
            return nullptr;
        Ref result = adoptRef(*new InternalDecoderHaiku(WTF::move(decoder), WTF::move(avc), config, WTF::move(outputCallback)));
        result->m_decoder->RegisterDecodeCompleteCallback(result.ptr());
        return result;
    }

    ~InternalDecoderHaiku()
    {
        m_decoder->RegisterDecodeCompleteCallback(nullptr);
        m_decoder->Release();
    }

    Ref<VideoDecoder::DecodePromise> decode(VideoEncodedData&& frame)
    {
        if (auto error = decodeNow(WTF::move(frame)))
            return VideoDecoder::DecodePromise::createAndReject(WTF::move(*error));
        return VideoDecoder::DecodePromise::createAndResolve();
    }

    // Decodes the chunk on the decoder's queue; the error if it failed.
    std::optional<String> decodeNow(VideoEncodedData&& frame)
    {
        assertIsCurrent(m_queue.get());
        if (m_isClosed)
            return "The decoder is closed"_s;
        auto data = frame.data->span();
        std::optional<Vector<uint8_t>> converted;
        if (m_avc) {
            converted = annexBFromAVC(data, *m_avc, frame.isKeyFrame);
            if (!converted)
                return "The H.264 chunk is not in the configured length-prefixed format"_s;
            data = converted->span();
        }
        // The RTP timestamp names the chunk, so decoders that hold pictures
        // back still label them with the chunk's own time.
        uint32_t label = ++m_nextLabel;
        m_pending.set(label, std::pair { frame.timestamp, frame.duration });
        if (m_pending.size() > 64)
            m_pending.remove(label - 64);
        webrtc::EncodedImage image;
        image.SetEncodedData(webrtc::EncodedImageBuffer::Create(data.data(), data.size()));
        image._frameType = frame.isKeyFrame ? webrtc::VideoFrameType::kVideoFrameKey : webrtc::VideoFrameType::kVideoFrameDelta;
        image.SetRtpTimestamp(label);
        auto error = m_decoder->Decode(image, false, 0);
        // WEBRTC_VIDEO_CODEC_NO_OUTPUT is returned for frames that are decoded but not shown, such as VP8 alternate reference frames.
        if (error && error != WEBRTC_VIDEO_CODEC_NO_OUTPUT)
            return makeString("Decoding failed with error "_s, error);
        return std::nullopt;
    }

    // Pictures a decoder holds back (H.264 B-frames) come out now; decoders
    // that hold none ignore the empty image.
    void drain()
    {
        assertIsCurrent(m_queue.get());
        if (m_isClosed)
            return;
        webrtc::EncodedImage image;
        m_decoder->Decode(image, false, 0);
    }

    void close() { m_isClosed = true; }
    WorkQueue& queue() { return m_queue.get(); }

private:
    InternalDecoderHaiku(std::unique_ptr<webrtc::VideoDecoder>&& decoder, std::optional<AVCConfiguration>&& avc, const VideoDecoder::Config& config, VideoDecoder::OutputCallback&& outputCallback)
        : m_decoder(WTF::move(decoder))
        , m_avc(WTF::move(avc))
        , m_outputCallback(WTF::move(outputCallback))
        , m_colorSpace(config.colorSpace)
        , m_queue(WorkQueue::create("WebCodecs video decoder"_s))
    {
    }

    int32_t Decoded(webrtc::VideoFrame& frame) final
    {
        if (m_isClosed)
            return 0;
        auto timing = m_pending.take(frame.rtp_timestamp());
        // Without a colour space from the page, pictures are BT.601, as VP8
        // defines and as Haiku's frames are converted to I420 for encoding.
        PlatformVideoColorSpace colorSpace = m_colorSpace.value_or(rec601ColorSpace());
        Ref<VideoFrame> videoFrame = videoFrameFromWebRTCBuffer(frame.video_frame_buffer(), MediaTime(timing.first, 1000000), VideoFrame::Rotation::None, WTF::move(colorSpace));
        m_outputCallback(VideoDecoder::DecodedFrame { WTF::move(videoFrame), timing.first, timing.second });
        return 0;
    }

    std::unique_ptr<webrtc::VideoDecoder> m_decoder;
    const std::optional<AVCConfiguration> m_avc;
    VideoDecoder::OutputCallback m_outputCallback;
    const std::optional<PlatformVideoColorSpace> m_colorSpace;
    const Ref<WorkQueue> m_queue;
    HashMap<uint32_t, std::pair<int64_t, std::optional<uint64_t>>, IntHash<uint32_t>, WTF::UnsignedWithZeroKeyHashTraits<uint32_t>> m_pending;
    uint32_t m_nextLabel { 0 };
    bool m_isClosed { false };
};

class VideoDecoderHaiku final : public VideoDecoder {
public:
    static Ref<VideoDecoderHaiku> create(Ref<InternalDecoderHaiku>&& decoder) { return adoptRef(*new VideoDecoderHaiku(WTF::move(decoder))); }

private:
    explicit VideoDecoderHaiku(Ref<InternalDecoderHaiku>&& decoder)
        : m_decoder(WTF::move(decoder))
    {
    }

    Ref<DecodePromise> decode(VideoEncodedData&& frame) final
    {
        return invokeAsync(m_decoder->queue(), [frame = WTF::move(frame).isolatedCopy(), decoder = m_decoder] mutable {
            return decoder->decode(WTF::move(frame));
        });
    }

    Ref<GenericPromise> flush() final
    {
        return invokeAsync(m_decoder->queue(), [decoder = m_decoder] {
            decoder->drain();
            return GenericPromise::createAndResolve();
        });
    }

    void reset() final { m_decoder->close(); }
    void close() final { m_decoder->close(); }

    const Ref<InternalDecoderHaiku> m_decoder;
};

// Decoding on the graphics card: a named hardware add-on (AMD's amduvd for
// H.264, HEVC and, where the add-on has them, VP9 and AV1; NVDEC for HEVC),
// as the media players use them (MediaDecoderSelectionHaiku.h). Such an
// add-on pulls its chunks while it decodes, so it runs on a thread of its
// own that waits for the page's chunks; a decode() is done when the add-on
// has taken its chunk, a flush() when the add-on has given back every
// picture. Where the add-on refuses the stream (a GPU without the codec) or
// fails on the way, the chunks from the last key frame go to the software
// decoder above and it carries on, without repeating pictures already out.
// H.264 and HEVC need their avcC/hvcC description (the add-ons read
// length-prefixed units), and the size must be given; "prefer-software" and
// SUMMIT_WEBCODECS_HARDWARE=0 keep everything in software. On arm64 (the
// Raspberry Pi's and the Cubie's add-ons, not tried with it) it is off unless
// SUMMIT_WEBCODECS_HARDWARE=1; an add-on that gives only RGB (the Cubie's,
// by default) is left for software.
class HardwareDecoderHaiku final : public ThreadSafeRefCounted<HardwareDecoderHaiku> {
public:
    static RefPtr<HardwareDecoderHaiku> create(const String& codecName, const webrtc::SdpVideoFormat& softwareFormat, const VideoDecoder::Config& config, VideoDecoder::OutputCallback& outputCallback)
    {
        static const bool allowed = [] {
            const char* value = std::getenv("SUMMIT_WEBCODECS_HARDWARE");
#if CPU(X86_64)
            return !value || std::strcmp(value, "0");
#else
            return value && !std::strcmp(value, "1");
#endif
        }();
        if (!allowed || config.decoding == VideoDecoder::HardwareAcceleration::No || !config.width || !config.height
            || config.width > 8192 || config.height > 8192)
            return nullptr;
        if ((isH264(softwareFormat) || isH265(softwareFormat)) && config.description.isEmpty())
            return nullptr;
        auto format = encodedVideoFormatHaiku(codecName, config.width, config.height);
        if (!format || !AddOnVideoDecoderHaiku::canDecode(*format, config.description.span()))
            return nullptr;
        Ref decoder = adoptRef(*new HardwareDecoderHaiku(*format, softwareFormat, config, WTF::move(outputCallback)));
        decoder->start();
        return decoder;
    }

    Ref<VideoDecoder::DecodePromise> decode(VideoEncodedData&& frame)
    {
        auto producer = makeUnique<VideoDecoder::DecodePromise::Producer>();
        Ref<VideoDecoder::DecodePromise> promise = producer->promise();
        Locker locker { m_lock };
        if (m_closed) {
            producer->reject("The decoder is closed"_s);
            return promise;
        }
        m_items.append(Item { WTF::move(frame), WTF::move(producer), nullptr });
        m_condition.notifyOne();
        return promise;
    }

    Ref<GenericPromise> flush()
    {
        auto producer = makeUnique<GenericPromise::Producer>();
        Ref<GenericPromise> promise = producer->promise();
        Locker locker { m_lock };
        if (m_closed) {
            producer->resolve();
            return promise;
        }
        m_items.append(Item { std::nullopt, nullptr, WTF::move(producer) });
        m_condition.notifyOne();
        return promise;
    }

    void close()
    {
        m_output->closed = true;
        Locker locker { m_lock };
        m_closed = true;
        m_condition.notifyAll();
    }

private:
    struct Item {
        std::optional<VideoEncodedData> chunk;
        std::unique_ptr<VideoDecoder::DecodePromise::Producer> decoded;
        std::unique_ptr<GenericPromise::Producer> flushed;
    };

    // The page's callback, shared with the software decoder after a fall
    // back. Pictures up to `skipThrough` were given out by the add-on.
    struct Output : ThreadSafeRefCounted<Output> {
        VideoDecoder::OutputCallback callback;
        // Nothing reaches the page after close() or reset().
        std::atomic<bool> closed { false };
        Lock lock;
        std::optional<int64_t> skipThrough WTF_GUARDED_BY_LOCK(lock);
        std::optional<int64_t> lastOutput WTF_GUARDED_BY_LOCK(lock);

        void deliver(std::expected<VideoDecoder::DecodedFrame, String>&& result, bool fromSoftware)
        {
            if (closed)
                return;
            {
                Locker locker { lock };
                if (result && fromSoftware && skipThrough) {
                    if (result->timestamp <= *skipThrough)
                        return;
                    skipThrough = std::nullopt;
                }
                if (result)
                    lastOutput = result->timestamp;
            }
            callback(WTF::move(result));
        }
    };

    HardwareDecoderHaiku(const media_format& format, const webrtc::SdpVideoFormat& softwareFormat, const VideoDecoder::Config& config, VideoDecoder::OutputCallback&& outputCallback)
        : m_format(format)
        , m_softwareFormat(softwareFormat)
        , m_config(config)
        , m_output(adoptRef(*new Output))
    {
        m_output->callback = WTF::move(outputCallback);
    }

    void start()
    {
        Thread::create("WebCodecs hardware video decoder"_s, [protectedThis = Ref { *this }] {
            protectedThis->run();
        })->detach();
    }

    // The add-on's chunk source: the page's next chunk, waited for.
    status_t nextChunk(const void** data, size_t* size, media_header* header)
    {
        // Settled once the lock is given back.
        std::unique_ptr<VideoDecoder::DecodePromise::Producer> taken;
        auto settle = makeScopeExit([&] {
            if (taken)
                taken->resolve();
        });
        Locker locker { m_lock };
        while (m_items.isEmpty() && !m_closed)
            m_condition.wait(m_lock);
        if (m_closed)
            return B_CANCELED;
        auto item = m_items.takeFirst();
        if (item.flushed) {
            m_flushing = WTF::move(item.flushed);
            return B_LAST_BUFFER_ERROR;
        }
        auto& chunk = *item.chunk;
        if (chunk.isKeyFrame)
            m_sinceKeyFrame.clear();
        if (m_sinceKeyFrame.size() < maximumReplayedChunks)
            m_sinceKeyFrame.append(VideoEncodedData { chunk.data.copyRef(), chunk.isKeyFrame, chunk.timestamp, chunk.duration });
        else
            m_replayIncomplete = true;
        m_durations.set(chunk.timestamp, chunk.duration);
        if (m_durations.size() > 256)
            m_durations.clear();
        m_current = WTF::move(chunk.data);
        *data = m_current->span().data();
        *size = m_current->size();
        std::memset(header, 0, sizeof(*header));
        header->type = B_MEDIA_ENCODED_VIDEO;
        header->start_time = item.chunk->timestamp;
        header->size_used = *size;
        taken = WTF::move(item.decoded);
        return B_OK;
    }

    void run()
    {
        auto addOn = AddOnVideoDecoderHaiku::create(m_format, m_config.description.span(), [this](const void** data, size_t* size, media_header* header) {
            return nextChunk(data, size, header);
        }, true, false);
        if (addOn && addOn->hasPlanes()) {
            std::fprintf(stderr, "Summit media: WebCodecs decodes on %s\n", addOn->codecInfo().pretty_name);
            if (decodeWithAddOn(*addOn))
                return;
        } else {
            Locker locker { m_lock };
            if (m_closed)
                return;
        }
        addOn = nullptr;
        decodeInSoftware();
    }

    // Returns false when the add-on failed and software should take over.
    bool decodeWithAddOn(AddOnVideoDecoderHaiku& addOn)
    {
        Vector<uint8_t> planes(addOn.planesSize());
        const auto layout = addOn.layout();
        for (;;) {
            int64 count = 0;
            media_header header;
            status_t status = addOn.decodePlanes(planes.mutableSpan().data(), &count, &header);
            if (status == B_OK && count == 1) {
                deliver(planes.span(), layout, header.start_time);
                continue;
            }
            if (status == B_OK && !count)
                continue;
            if (status == B_LAST_BUFFER_ERROR) {
                // The flush's chunks are all out; the next chunk is a key frame.
                std::unique_ptr<GenericPromise::Producer> flushed;
                {
                    Locker locker { m_lock };
                    flushed = WTF::move(m_flushing);
                    m_sinceKeyFrame.clear();
                    m_replayIncomplete = false;
                }
                if (flushed)
                    flushed->resolve();
                if (addOn.seekedTo(0, 0) != B_OK)
                    return false;
                continue;
            }
            Locker locker { m_lock };
            if (m_closed || status == B_CANCELED)
                return true;
            std::fprintf(stderr, "Summit media: WebCodecs hardware decoding failed (%s); software takes over\n", strerror(status));
            return false;
        }
    }

    void deliver(std::span<const uint8_t> planes, const AddOnVideoDecoderHaiku::I420Layout& layout, int64_t timestamp)
    {
        std::optional<uint64_t> duration;
        {
            Locker locker { m_lock };
            duration = m_durations.take(timestamp);
        }
        // Without a colour space from the page, as the media players take
        // pictures that say nothing (I420Layout::bt709()).
        PlatformVideoColorSpace colorSpace = m_config.colorSpace.value_or(layout.bt709()
            ? PlatformVideoColorSpace { PlatformVideoColorPrimaries::Bt709, PlatformVideoTransferCharacteristics::Bt709, PlatformVideoMatrixCoefficients::Bt709, false }
            : rec601ColorSpace());
        IntSize size(layout.width, layout.height);
        Ref frame = VideoFrameHaiku::create(layout.nv12 ? VideoFrameHaiku::Format::NV12 : VideoFrameHaiku::Format::I420, size, MediaTime(timestamp, 1000000), false, VideoFrame::Rotation::None, WTF::move(colorSpace));
        const unsigned chromaRows = (layout.height + 1) / 2;
        const size_t chromaBytes = layout.nv12 ? (layout.width + 1) / 2 * 2 : (layout.width + 1) / 2;
        for (unsigned plane = 0; plane < frame->planeCount(); ++plane) {
            const auto& target = frame->plane(plane);
            const uint8_t* source = planes.data() + (plane ? layout.chromaOffset(plane) : 0);
            const size_t sourceStride = plane ? layout.chromaRowBytes() : layout.lumaRowBytes;
            const unsigned rows = plane ? chromaRows : layout.height;
            const size_t bytes = std::min(plane ? chromaBytes : size_t(layout.width), target.stride);
            for (unsigned y = 0; y < rows; ++y)
                std::memcpy(target.data + y * target.stride, source + y * sourceStride, bytes);
        }
        m_output->deliver(VideoDecoder::DecodedFrame { WTF::move(frame), timestamp, duration }, false);
    }

    // The software decoder from here on: the chunks since the last key frame
    // first (pictures the add-on gave out are not given again), then the rest.
    void decodeInSoftware()
    {
        Vector<VideoEncodedData> replay;
        std::unique_ptr<GenericPromise::Producer> flushing;
        bool replayIncomplete = false;
        {
            Locker locker { m_lock };
            replayIncomplete = m_replayIncomplete;
            replay = std::exchange(m_sinceKeyFrame, { });
            flushing = WTF::move(m_flushing);
        }
        {
            Locker locker { m_output->lock };
            m_output->skipThrough = m_output->lastOutput;
        }
        RefPtr software = replayIncomplete ? nullptr : InternalDecoderHaiku::create(m_softwareFormat, m_config, [output = m_output](std::expected<VideoDecoder::DecodedFrame, String>&& result) {
            output->deliver(WTF::move(result), true);
        });
        if (!software) {
            // Too far from a key frame to carry on, or no software decoder.
            callOutputError();
            close();
            if (flushing)
                flushing->resolve();
            rejectRemaining();
            return;
        }
        auto decodeChunk = [this, software](VideoEncodedData&& chunk) {
            software->queue().dispatch([software, output = m_output, chunk = WTF::move(chunk)] mutable {
                if (auto error = software->decodeNow(WTF::move(chunk)))
                    output->deliver(makeUnexpected(WTF::move(*error)), true);
            });
        };
        auto drain = [software](std::unique_ptr<GenericPromise::Producer>&& flushed) {
            software->queue().dispatch([software, flushed = WTF::move(flushed)] mutable {
                software->drain();
                if (flushed)
                    flushed->resolve();
            });
        };
        for (auto& chunk : replay)
            decodeChunk(WTF::move(chunk));
        if (flushing)
            drain(WTF::move(flushing));
        for (;;) {
            std::optional<Item> item;
            {
                Locker locker { m_lock };
                while (m_items.isEmpty() && !m_closed)
                    m_condition.wait(m_lock);
                if (m_closed)
                    break;
                item.emplace(m_items.takeFirst());
            }
            if (item->flushed) {
                drain(WTF::move(item->flushed));
                continue;
            }
            decodeChunk(WTF::move(*item->chunk));
            item->decoded->resolve();
        }
        software->queue().dispatch([software] {
            software->close();
        });
        rejectRemaining();
    }

    void callOutputError()
    {
        m_output->deliver(makeUnexpected("Decoding failed"_s), false);
    }

    void rejectRemaining()
    {
        Deque<Item> items;
        {
            Locker locker { m_lock };
            items = std::exchange(m_items, { });
        }
        for (auto& item : items) {
            if (item.decoded)
                item.decoded->reject("The decoder is closed"_s);
            if (item.flushed)
                item.flushed->resolve();
        }
    }

    // Enough for two seconds of 60 fps between key frames, as a page's
    // stream normally has; past it a failure is an error instead.
    static constexpr size_t maximumReplayedChunks = 600;

    const media_format m_format;
    const webrtc::SdpVideoFormat m_softwareFormat;
    const VideoDecoder::Config m_config;
    const Ref<Output> m_output;
    Lock m_lock;
    Condition m_condition;
    Deque<Item> m_items WTF_GUARDED_BY_LOCK(m_lock);
    bool m_closed WTF_GUARDED_BY_LOCK(m_lock) { false };
    std::unique_ptr<GenericPromise::Producer> m_flushing WTF_GUARDED_BY_LOCK(m_lock);
    Vector<VideoEncodedData> m_sinceKeyFrame WTF_GUARDED_BY_LOCK(m_lock);
    bool m_replayIncomplete WTF_GUARDED_BY_LOCK(m_lock) { false };
    HashMap<int64_t, std::optional<uint64_t>, WTF::IntHash<int64_t>, WTF::SignedWithZeroKeyHashTraits<int64_t>> m_durations WTF_GUARDED_BY_LOCK(m_lock);
    // The chunk the add-on has now; it stays until the next is taken.
    RefPtr<SharedBuffer> m_current;
};

class HardwareVideoDecoderHaiku final : public VideoDecoder {
public:
    static Ref<HardwareVideoDecoderHaiku> create(Ref<HardwareDecoderHaiku>&& decoder) { return adoptRef(*new HardwareVideoDecoderHaiku(WTF::move(decoder))); }
    ~HardwareVideoDecoderHaiku() { m_decoder->close(); }

private:
    explicit HardwareVideoDecoderHaiku(Ref<HardwareDecoderHaiku>&& decoder)
        : m_decoder(WTF::move(decoder))
    {
    }

    Ref<DecodePromise> decode(VideoEncodedData&& frame) final { return m_decoder->decode(WTF::move(frame).isolatedCopy()); }
    Ref<GenericPromise> flush() final { return m_decoder->flush(); }
    void reset() final { m_decoder->close(); }
    void close() final { m_decoder->close(); }

    const Ref<HardwareDecoderHaiku> m_decoder;
};

} // namespace

void createLibWebRTCVideoDecoderHaiku(const String& codecName, const VideoDecoder::Config& config, VideoDecoder::CreateCallback&& callback, VideoDecoder::OutputCallback&& outputCallback)
{
    auto format = sdpFormatForCodec(codecName);
    if (format) {
        if (RefPtr hardware = HardwareDecoderHaiku::create(codecName, *format, config, outputCallback)) {
            callback(Ref<VideoDecoder> { HardwareVideoDecoderHaiku::create(hardware.releaseNonNull()) });
            return;
        }
    }
    RefPtr decoder = format ? InternalDecoderHaiku::create(*format, config, WTF::move(outputCallback)) : nullptr;
    if (!decoder) {
        callback(makeUnexpected("Not supported"_s));
        return;
    }
    callback(Ref<VideoDecoder> { VideoDecoderHaiku::create(decoder.releaseNonNull()) });
}

// Encoding.

namespace {

static constexpr double defaultFrameRate = 30;

class InternalEncoderHaiku final : public ThreadSafeRefCounted<InternalEncoderHaiku>, public webrtc::EncodedImageCallback {
public:
    static RefPtr<InternalEncoderHaiku> create(const String& codecName, const webrtc::SdpVideoFormat& format, const VideoEncoder::Config& config, VideoEncoder::DescriptionCallback&& descriptionCallback, VideoEncoder::OutputCallback&& outputCallback)
    {
        if (!config.width || !config.height || config.width > 8192 || config.height > 8192)
            return nullptr;
        auto factory = createVideoEncoderFactoryHaiku();
        auto encoder = factory ? factory->Create(webrtc::EnvironmentFactory().Create(), format) : nullptr;
        if (!encoder)
            return nullptr;
        webrtc::VideoCodec codec;
        codec.width = config.width;
        codec.height = config.height;
        codec.maxFramerate = 100;
        unsigned temporalLayers = 1;
        switch (config.scalabilityMode) {
        case VideoEncoder::ScalabilityMode::L1T1:
            codec.SetScalabilityMode(webrtc::ScalabilityMode::kL1T1);
            break;
        case VideoEncoder::ScalabilityMode::L1T2:
            temporalLayers = 2;
            codec.SetScalabilityMode(webrtc::ScalabilityMode::kL1T2);
            break;
        case VideoEncoder::ScalabilityMode::L1T3:
            temporalLayers = 3;
            codec.SetScalabilityMode(webrtc::ScalabilityMode::kL1T3);
            break;
        }
        if (format.name == "VP8") {
            codec.codecType = webrtc::kVideoCodecVP8;
            codec.VP8()->numberOfTemporalLayers = temporalLayers;
        } else if (format.name == "VP9") {
            codec.codecType = webrtc::kVideoCodecVP9;
            codec.VP9()->numberOfSpatialLayers = 1;
        } else {
            if (temporalLayers > 1)
                return nullptr;
            codec.codecType = webrtc::kVideoCodecH264;
        }
        auto bitRate = config.bitRate ? config.bitRate : 3 * config.width * config.height;
        codec.startBitrate = bitRate / 1000;
        codec.maxBitrate = bitRate / 1000;
        constexpr int maximumPayloadSize = 1440;
        if (encoder->InitEncode(&codec, webrtc::VideoEncoder::Settings { webrtc::VideoEncoder::Capabilities { true }, static_cast<int>(webrtc::cpu_info::DetectNumberOfCores()), maximumPayloadSize }))
            return nullptr;
        Ref result = adoptRef(*new InternalEncoderHaiku(codecName, WTF::move(encoder), isH264(format), temporalLayers > 1, config, WTF::move(descriptionCallback), WTF::move(outputCallback)));
        result->m_encoder->RegisterEncodeCompleteCallback(result.ptr());
        result->setRates(0, 0);
        return result;
    }

    ~InternalEncoderHaiku()
    {
        m_encoder->RegisterEncodeCompleteCallback(nullptr);
        m_encoder->Release();
    }

    Ref<VideoEncoder::EncodePromise> encode(VideoEncoder::RawFrame&& rawFrame, bool shouldGenerateKeyFrame)
    {
        assertIsCurrent(m_queue.get());
        if (m_isClosed)
            return VideoEncoder::EncodePromise::createAndReject("The encoder is closed"_s);
        RefPtr frame = dynamicDowncast<VideoFrameHaiku>(rawFrame.frame.get());
        if (frame && frame->size() != IntSize(m_config.width, m_config.height))
            frame = frame->resizedTo({ static_cast<int>(m_config.width), static_cast<int>(m_config.height) });
        auto buffer = frame ? webRTCBufferFromVideoFrame(*frame) : nullptr;
        if (!buffer)
            return VideoEncoder::EncodePromise::createAndReject("The frame cannot be encoded"_s);
        // libwebrtc wants positive, increasing times.
        if (rawFrame.timestamp + m_timestampOffset <= 0)
            m_timestampOffset = 1 - rawFrame.timestamp;
        m_timestamp = rawFrame.timestamp;
        m_duration = rawFrame.duration;
        webrtc::VideoFrame videoFrame { buffer, webrtc::kVideoRotation_0, rawFrame.timestamp + m_timestampOffset };
        std::vector<webrtc::VideoFrameType> frameTypes { (shouldGenerateKeyFrame || !m_hasEncoded) ? webrtc::VideoFrameType::kVideoFrameKey : webrtc::VideoFrameType::kVideoFrameDelta };
        auto error = m_encoder->Encode(videoFrame, &frameTypes);
        if (error)
            return VideoEncoder::EncodePromise::createAndReject(makeString("Encoding failed with error "_s, error));
        m_hasEncoded = true;
        return VideoEncoder::EncodePromise::createAndResolve();
    }

    void setRates(uint64_t bitRate, double frameRate)
    {
        if (bitRate)
            m_config.bitRate = bitRate;
        if (frameRate)
            m_config.frameRate = frameRate;
        auto total = m_config.bitRate ? m_config.bitRate : 3 * m_config.width * m_config.height;
        webrtc::VideoBitrateAllocation allocation;
        switch (m_config.scalabilityMode) {
        case VideoEncoder::ScalabilityMode::L1T1:
            allocation.SetBitrate(0, 0, total);
            break;
        case VideoEncoder::ScalabilityMode::L1T2:
            allocation.SetBitrate(0, 0, total * 0.6);
            allocation.SetBitrate(0, 1, total * 0.4);
            break;
        case VideoEncoder::ScalabilityMode::L1T3:
            allocation.SetBitrate(0, 0, total * 0.5);
            allocation.SetBitrate(0, 1, total * 0.2);
            allocation.SetBitrate(0, 2, total * 0.3);
            break;
        }
        m_encoder->SetRates({ allocation, m_config.frameRate ? m_config.frameRate : defaultFrameRate });
    }

    void close() { m_isClosed = true; }
    WorkQueue& queue() { return m_queue.get(); }

private:
    InternalEncoderHaiku(const String& codecName, std::unique_ptr<webrtc::VideoEncoder>&& encoder, bool h264, bool temporalLayers, const VideoEncoder::Config& config, VideoEncoder::DescriptionCallback&& descriptionCallback, VideoEncoder::OutputCallback&& outputCallback)
        : m_codecName(codecName.isolatedCopy())
        , m_encoder(WTF::move(encoder))
        , m_isH264(h264)
        , m_hasTemporalLayers(temporalLayers)
        , m_config(config)
        , m_descriptionCallback(WTF::move(descriptionCallback))
        , m_outputCallback(WTF::move(outputCallback))
        , m_queue(WorkQueue::create("WebCodecs video encoder"_s))
    {
    }

    // H.264 in WebCodecs' default "avc" format: length-prefixed NAL units,
    // with the parameter sets in an avcC description.
    Vector<uint8_t> avcFromAnnexB(std::span<const uint8_t> data, std::optional<Vector<uint8_t>>& description)
    {
        Vector<uint8_t> result;
        std::span<const uint8_t> sps, pps;
        for (auto unit : annexBUnits(data)) {
            if (unit.empty())
                continue;
            auto type = unit[0] & 0x1f;
            if (type == 7) {
                sps = unit;
                continue;
            }
            if (type == 8) {
                pps = unit;
                continue;
            }
            uint32_t length = unit.size();
            result.appendList({ static_cast<uint8_t>(length >> 24), static_cast<uint8_t>(length >> 16), static_cast<uint8_t>(length >> 8), static_cast<uint8_t>(length) });
            result.append(unit);
        }
        if (sps.size() >= 4 && !pps.empty()) {
            Vector<uint8_t> record { 1, sps[1], sps[2], sps[3], 0xff, 0xe1, static_cast<uint8_t>(sps.size() >> 8), static_cast<uint8_t>(sps.size()) };
            record.append(sps);
            record.appendList({ static_cast<uint8_t>(1), static_cast<uint8_t>(pps.size() >> 8), static_cast<uint8_t>(pps.size()) });
            record.append(pps);
            if (record != m_lastDescription) {
                m_lastDescription = record;
                description = WTF::move(record);
            }
        }
        return result;
    }

    Result OnEncodedImage(const webrtc::EncodedImage& image, const webrtc::CodecSpecificInfo*) final
    {
        if (m_isClosed)
            return Result { Result::OK };
        auto data = unsafeMakeSpan(image.data(), image.size());
        std::optional<Vector<uint8_t>> description;
        Vector<uint8_t> bytes = m_isH264 && !m_config.useAnnexB ? avcFromAnnexB(data, description) : Vector<uint8_t> { data };
        std::optional<unsigned> temporalIndex;
        if (m_hasTemporalLayers) {
            if (auto index = image.TemporalIndex())
                temporalIndex = *index;
        }
        if (m_needsDescription || description) {
            m_needsDescription = false;
            VideoEncoder::ActiveConfiguration configuration;
            configuration.codec = m_codecName;
            configuration.visibleWidth = m_config.width;
            configuration.visibleHeight = m_config.height;
            configuration.description = WTF::move(description);
            configuration.colorSpace = rec601ColorSpace();
            m_descriptionCallback(WTF::move(configuration));
        }
        m_outputCallback({ WTF::move(bytes), image._frameType == webrtc::VideoFrameType::kVideoFrameKey, m_timestamp, m_duration, temporalIndex });
        return Result { Result::OK };
    }

    void OnFrameDropped(uint32_t, int, bool) final { }

    const String m_codecName;
    std::unique_ptr<webrtc::VideoEncoder> m_encoder;
    const bool m_isH264;
    const bool m_hasTemporalLayers;
    VideoEncoder::Config m_config;
    VideoEncoder::DescriptionCallback m_descriptionCallback;
    VideoEncoder::OutputCallback m_outputCallback;
    const Ref<WorkQueue> m_queue;
    Vector<uint8_t> m_lastDescription;
    int64_t m_timestamp { 0 };
    int64_t m_timestampOffset { 0 };
    std::optional<uint64_t> m_duration;
    bool m_hasEncoded { false };
    bool m_needsDescription { true };
    bool m_isClosed { false };
};

class VideoEncoderHaiku final : public VideoEncoder {
public:
    static Ref<VideoEncoderHaiku> create(Ref<InternalEncoderHaiku>&& encoder) { return adoptRef(*new VideoEncoderHaiku(WTF::move(encoder))); }

private:
    explicit VideoEncoderHaiku(Ref<InternalEncoderHaiku>&& encoder)
        : m_encoder(WTF::move(encoder))
    {
    }

    Ref<EncodePromise> encode(RawFrame&& frame, bool shouldGenerateKeyFrame) final
    {
        return invokeAsync(m_encoder->queue(), [frame = WTF::move(frame), shouldGenerateKeyFrame, encoder = m_encoder] mutable {
            return encoder->encode(WTF::move(frame), shouldGenerateKeyFrame);
        });
    }

    Ref<GenericPromise> setRates(uint64_t bitRate, double frameRate) final
    {
        return invokeAsync(m_encoder->queue(), [encoder = m_encoder, bitRate, frameRate] {
            encoder->setRates(bitRate, frameRate);
            return GenericPromise::createAndResolve();
        });
    }

    Ref<GenericPromise> flush() final
    {
        // The encoders output each frame as it is encoded.
        return invokeAsync(m_encoder->queue(), [] { return GenericPromise::createAndResolve(); });
    }

    void reset() final { m_encoder->close(); }
    void close() final { m_encoder->close(); }

    const Ref<InternalEncoderHaiku> m_encoder;
};

} // namespace

void createLibWebRTCVideoEncoderHaiku(const String& codecName, const VideoEncoder::Config& config, VideoEncoder::CreateCallback&& callback, VideoEncoder::DescriptionCallback&& descriptionCallback, VideoEncoder::OutputCallback&& outputCallback)
{
    auto format = sdpFormatForCodec(codecName);
    RefPtr encoder = format ? InternalEncoderHaiku::create(codecName, *format, config, WTF::move(descriptionCallback), WTF::move(outputCallback)) : nullptr;
    if (!encoder) {
        callback(makeUnexpected("Not supported"_s));
        return;
    }
    callback(Ref<VideoEncoder> { VideoEncoderHaiku::create(encoder.releaseNonNull()) });
}

} // namespace WebCore

#endif // ENABLE(WEB_CODECS) && USE(LIBWEBRTC) && PLATFORM(HAIKU)
