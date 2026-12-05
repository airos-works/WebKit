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
#include "MediaRecorderPrivateHaiku.h"

#if ENABLE(MEDIA_RECORDER) && PLATFORM(HAIKU) && USE(LIBWEBRTC)

#include "ContentType.h"
#include "HaikuAudioData.h"
#include "MediaStreamPrivate.h"
#include "SharedBuffer.h"
#include "VideoFrameHaiku.h"
#include <wtf/Deque.h>
#include <wtf/Lock.h>
#include <wtf/MainThread.h>
#include <wtf/NumberOfCores.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/text/StringBuilder.h>
#include <wtf/WorkQueue.h>
#include <wtf/text/MakeString.h>

WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <mkvmuxer/mkvmuxer.h>
#include <opus.h>
#include <vpx/vp8cx.h>
#include <vpx/vpx_encoder.h>
#include <third_party/openh264/src/codec/api/wels/codec_api.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END

namespace webrtc {
// libopenh264.so.7 loads, and is the version this was built against
// (h264_encoder_haiku.cc, which also defines WelsCreateSVCEncoder).
bool IsOpenH264EncoderAvailableHaiku();
}

namespace WebCore {

// Opus takes 48 kHz; recordings are stereo (a mono source is doubled).
static constexpr unsigned opusRate = 48000;
static constexpr unsigned opusChannels = 2;
static constexpr unsigned opusFrame = 960; // 20 ms
// Video frames waiting for the encoder beyond this are dropped.
static constexpr unsigned maximumQueuedVideoFrames = 4;

enum class VideoCodec : uint8_t { None, VP8, VP9, H264 };
// WebM (VP8/VP9, Opus) or fragmented MP4 (H.264, Opus), Safari's default.
enum class Container : uint8_t { WebM, MP4 };

// ISO base media file boxes, big-endian.
class BoxWriter {
public:
    void u8(uint8_t value) { m_data.append(value); }
    void u16(uint16_t value) { u8(value >> 8); u8(value); }
    void u24(uint32_t value) { u8(value >> 16); u16(value); }
    void u32(uint32_t value) { u16(value >> 16); u16(value); }
    void u64(uint64_t value) { u32(value >> 32); u32(value); }
    void bytes(std::span<const uint8_t> data) { m_data.append(data); }
    void zeros(size_t count)
    {
        for (size_t index = 0; index < count; ++index)
            m_data.append(0);
    }
    void fourcc(const char* code) { bytes({ reinterpret_cast<const uint8_t*>(code), 4 }); }
    // Starts a box; end() writes its size.
    size_t begin(const char* type)
    {
        size_t start = m_data.size();
        u32(0);
        fourcc(type);
        return start;
    }
    size_t beginFull(const char* type, uint8_t version, uint32_t flags)
    {
        size_t start = begin(type);
        u8(version);
        u24(flags);
        return start;
    }
    void end(size_t start) { patch32(start, m_data.size() - start); }
    void patch32(size_t at, uint32_t value)
    {
        m_data[at] = value >> 24;
        m_data[at + 1] = value >> 16;
        m_data[at + 2] = value >> 8;
        m_data[at + 3] = value;
    }
    size_t size() const { return m_data.size(); }
    Vector<uint8_t> take() { return std::exchange(m_data, { }); }

private:
    Vector<uint8_t> m_data;
};

// libwebm writes into memory; fetchData() takes what is there.
class WebMWriter final : public mkvmuxer::IMkvWriter {
public:
    mkvmuxer::int32 Write(const void* buffer, mkvmuxer::uint32 length) final
    {
        m_data.append(std::span<const uint8_t>(static_cast<const uint8_t*>(buffer), length));
        m_position += length;
        return 0;
    }
    mkvmuxer::int64 Position() const final { return m_position; }
    mkvmuxer::int32 Position(mkvmuxer::int64) final { return -1; }
    bool Seekable() const final { return false; }
    void ElementStartNotify(mkvmuxer::uint64, mkvmuxer::int64) final { }

    Vector<uint8_t> take() { return std::exchange(m_data, { }); }

private:
    Vector<uint8_t> m_data;
    mkvmuxer::int64 m_position { 0 };
};

class HaikuWebMRecorder final : public ThreadSafeRefCounted<HaikuWebMRecorder, WTF::DestructionThread::Main> {
public:
    static Ref<HaikuWebMRecorder> create(Container container, VideoCodec codec, bool hasAudio, unsigned videoBitRate, unsigned audioBitRate, double videoFrameRate)
    {
        return adoptRef(*new HaikuWebMRecorder(container, codec, hasAudio, videoBitRate, audioBitRate, videoFrameRate));
    }

    ~HaikuWebMRecorder()
    {
        if (m_vpxReady)
            vpx_codec_destroy(&m_vpx);
        if (m_h264) {
            m_h264->Uninitialize();
            WelsDestroySVCEncoder(m_h264);
        }
        if (m_opus)
            opus_encoder_destroy(m_opus);
    }

    // Any thread.
    void appendVideo(Ref<VideoFrameHaiku>&& frame, bool black)
    {
        auto time = elapsed();
        if (!time)
            return;
        if (m_queuedVideoFrames >= maximumQueuedVideoFrames)
            return;
        ++m_queuedVideoFrames;
        m_queue->dispatch([protectedThis = Ref { *this }, frame = WTF::move(frame), black, time = *time]() mutable {
            --protectedThis->m_queuedVideoFrames;
            protectedThis->encodeVideo(WTF::move(frame), black, time);
        });
    }

    void appendAudio(std::span<const float> samples, unsigned channels, double rate, bool silent)
    {
        auto time = elapsed();
        if (!time || !channels || rate <= 0)
            return;
        Vector<float> copy(samples);
        m_queue->dispatch([protectedThis = Ref { *this }, samples = WTF::move(copy), channels, rate, silent, time = *time]() mutable {
            protectedThis->encodeAudio(WTF::move(samples), channels, rate, silent, time);
        });
    }

    // Main thread.
    void start()
    {
        Locker locker { m_timeLock };
        m_start = MonotonicTime::now();
    }

    void pause()
    {
        Locker locker { m_timeLock };
        if (!m_pausedAt)
            m_pausedAt = MonotonicTime::now();
    }

    void resume()
    {
        {
            Locker locker { m_timeLock };
            if (m_pausedAt) {
                m_pausedDuration += MonotonicTime::now() - *m_pausedAt;
                m_pausedAt = std::nullopt;
            }
        }
        m_queue->dispatch([protectedThis = Ref { *this }] {
            // The audio clock picks up from the next samples' arrival.
            protectedThis->m_audioAnchored = false;
        });
    }

    void stop(CompletionHandler<void()>&& completionHandler)
    {
        {
            Locker locker { m_timeLock };
            m_stopped = true;
        }
        m_queue->dispatch([protectedThis = Ref { *this }, completionHandler = WTF::move(completionHandler)]() mutable {
            protectedThis->finish();
            callOnMainThread(WTF::move(completionHandler));
        });
    }

    void fetch(CompletionHandler<void(Ref<FragmentedSharedBuffer>&&, double)>&& completionHandler)
    {
        m_queue->dispatch([protectedThis = Ref { *this }, completionHandler = WTF::move(completionHandler)]() mutable {
            if (protectedThis->m_container == Container::MP4)
                protectedThis->writeFragment(false);
            auto data = protectedThis->m_container == Container::MP4 ? protectedThis->m_mp4.take() : protectedThis->m_writer.take();
            double timecode = protectedThis->m_lastFetchTime;
            protectedThis->m_lastFetchTime = protectedThis->m_latestTime.milliseconds();
            callOnMainThread([completionHandler = WTF::move(completionHandler), data = WTF::move(data), timecode]() mutable {
                completionHandler(SharedBuffer::create(WTF::move(data)), timecode);
            });
        });
    }

private:
    HaikuWebMRecorder(Container container, VideoCodec codec, bool hasAudio, unsigned videoBitRate, unsigned audioBitRate, double videoFrameRate)
        : m_queue(WorkQueue::create("Summit MediaRecorder"_s))
        , m_container(container)
        , m_videoCodec(codec)
        , m_hasAudio(hasAudio)
        , m_videoBitRate(videoBitRate)
        , m_audioBitRate(audioBitRate)
        , m_videoFrameRate(videoFrameRate > 0 && videoFrameRate <= 240 ? videoFrameRate : 30)
    {
    }

    // Time since start, without pauses; nothing while paused or stopped.
    std::optional<Seconds> elapsed()
    {
        Locker locker { m_timeLock };
        if (!m_start || m_pausedAt || m_stopped)
            return std::nullopt;
        return MonotonicTime::now() - *m_start - m_pausedDuration;
    }

    // Work queue from here on.

    bool startSegment()
    {
        if (m_segmentStarted)
            return true;
        if (m_videoCodec != VideoCodec::None && m_videoSize.isEmpty())
            return false;
        if (m_container == Container::MP4) {
            // Track 1 is the video when there is one. The boxes describing
            // the tracks wait for the first fragment (writeFragment()): the
            // H.264 parameter sets come with the first key frame.
            if (m_videoCodec != VideoCodec::None)
                m_videoTrack = 1;
            if (m_hasAudio && ensureOpus())
                m_audioTrack = m_videoTrack + 1;
            m_segmentStarted = true;
            return true;
        }
        if (!m_segment.Init(&m_writer))
            return false;
        m_segment.set_mode(mkvmuxer::Segment::kLive);
        m_segment.OutputCues(false);
        m_segment.GetSegmentInfo()->set_writing_app("Summit");
        m_segment.GetSegmentInfo()->set_muxing_app("Summit");
        if (m_videoCodec != VideoCodec::None) {
            m_videoTrack = m_segment.AddVideoTrack(m_videoSize.width(), m_videoSize.height(), 0);
            if (auto* track = static_cast<mkvmuxer::VideoTrack*>(m_segment.GetTrackByNumber(m_videoTrack))) {
                track->set_codec_id(m_videoCodec == VideoCodec::VP9 ? mkvmuxer::Tracks::kVp9CodecId : mkvmuxer::Tracks::kVp8CodecId);
                // The nominal rate, as Chrome writes it: a live file has no
                // duration or index to work it out from, and players that
                // count frames (Haiku's FFmpeg reader) otherwise take the
                // timestamps' unit, a thousand a second, as the rate.
                track->set_frame_rate(m_videoFrameRate);
            }
        }
        if (m_hasAudio && ensureOpus()) {
            m_audioTrack = m_segment.AddAudioTrack(opusRate, opusChannels, 0);
            if (auto* track = static_cast<mkvmuxer::AudioTrack*>(m_segment.GetTrackByNumber(m_audioTrack))) {
                track->set_codec_id(mkvmuxer::Tracks::kOpusCodecId);
                // OpusHead, RFC 7845.
                uint8_t head[19] = { 'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, opusChannels,
                    uint8_t(m_opusPreSkip & 0xff), uint8_t(m_opusPreSkip >> 8),
                    uint8_t(opusRate & 0xff), uint8_t((opusRate >> 8) & 0xff), uint8_t((opusRate >> 16) & 0xff), uint8_t(opusRate >> 24),
                    0, 0, 0 };
                track->SetCodecPrivate(head, sizeof(head));
                track->set_codec_delay(uint64_t(m_opusPreSkip) * 1000000000ull / opusRate);
                track->set_seek_pre_roll(80000000);
            }
        }
        m_segmentStarted = true;
        return true;
    }

    bool ensureOpus()
    {
        if (m_opus)
            return true;
        int error = 0;
        m_opus = opus_encoder_create(opusRate, opusChannels, OPUS_APPLICATION_AUDIO, &error);
        if (!m_opus || error != OPUS_OK) {
            m_opus = nullptr;
            return false;
        }
        opus_encoder_ctl(m_opus, OPUS_SET_BITRATE(std::clamp<int>(m_audioBitRate, 6000, 510000)));
        opus_int32 lookahead = 0;
        opus_encoder_ctl(m_opus, OPUS_GET_LOOKAHEAD(&lookahead));
        m_opusPreSkip = lookahead;
        return true;
    }

    bool ensureVPX(IntSize size)
    {
        if (m_vpxReady)
            return true;
        vpx_codec_iface_t* interface = m_videoCodec == VideoCodec::VP9 ? vpx_codec_vp9_cx() : vpx_codec_vp8_cx();
        vpx_codec_enc_cfg_t config;
        if (vpx_codec_enc_config_default(interface, &config, 0))
            return false;
        config.g_w = size.width();
        config.g_h = size.height();
        config.g_timebase.num = 1;
        config.g_timebase.den = 1000;
        config.rc_target_bitrate = std::max(m_videoBitRate / 1000, 100u);
        config.rc_end_usage = VPX_VBR;
        config.g_lag_in_frames = 0;
        config.g_error_resilient = 0;
        config.kf_mode = VPX_KF_AUTO;
        config.kf_max_dist = 300;
        config.g_threads = std::min(std::max(WTF::numberOfProcessorCores() / 2, 1), 8);
        if (vpx_codec_enc_init(&m_vpx, interface, &config, 0))
            return false;
        if (m_videoCodec == VideoCodec::VP9) {
            vpx_codec_control(&m_vpx, VP8E_SET_CPUUSED, 7);
            vpx_codec_control(&m_vpx, VP9E_SET_ROW_MT, 1);
            vpx_codec_control(&m_vpx, VP9E_SET_TILE_COLUMNS, size.width() >= 1280 ? 2 : 1);
        } else
            vpx_codec_control(&m_vpx, VP8E_SET_CPUUSED, -8);
        m_vpxReady = true;
        return true;
    }

    void encodeVideo(Ref<VideoFrameHaiku>&& frame, bool black, Seconds time)
    {
        if (m_finished)
            return;
        if (m_videoSize.isEmpty()) {
            m_videoSize = frame->presentationSize();
            if (frame->rotation() == VideoFrame::Rotation::Left || frame->rotation() == VideoFrame::Rotation::Right)
                m_videoSize = m_videoSize.transposedSize();
        }
        if (m_videoCodec == VideoCodec::H264) {
            // Even sizes: I420 chroma planes and the encoder want them.
            m_videoSize = { m_videoSize.width() & ~1, m_videoSize.height() & ~1 };
        }
        if (m_videoSize.isEmpty() || !(m_videoCodec == VideoCodec::H264 ? ensureH264(m_videoSize) : ensureVPX(m_videoSize)) || !startSegment())
            return;

        RefPtr<VideoFrameHaiku> picture = frame.ptr();
        if (picture->rotation() != VideoFrame::Rotation::None)
            picture = picture->uprightCopy();
        if (picture && picture->format() != VideoFrameHaiku::Format::I420)
            picture = picture->convertedTo(VideoFrameHaiku::Format::I420);
        if (picture && picture->size() != m_videoSize)
            picture = picture->resizedTo(m_videoSize);
        if (!picture)
            return;
        if (black) {
            auto blackPicture = VideoFrameHaiku::create(VideoFrameHaiku::Format::I420, m_videoSize, picture->presentationTime());
            for (unsigned plane = 0; plane < 3; ++plane) {
                auto& data = blackPicture->plane(plane);
                size_t rows = plane ? (m_videoSize.height() + 1) / 2 : m_videoSize.height();
                memset(data.data, plane ? 128 : 16, data.stride * rows);
            }
            picture = WTF::move(blackPicture);
        }

        if (m_videoCodec == VideoCodec::H264) {
            encodeH264(*picture, time);
            return;
        }

        vpx_image_t image;
        vpx_img_wrap(&image, VPX_IMG_FMT_I420, m_videoSize.width(), m_videoSize.height(), 1, picture->plane(0).data);
        for (unsigned plane = 0; plane < 3; ++plane) {
            image.planes[plane] = picture->plane(plane).data;
            image.stride[plane] = picture->plane(plane).stride;
        }

        int64_t pts = time.milliseconds();
        if (pts <= m_lastVideoPts)
            pts = m_lastVideoPts + 1;
        unsigned long duration = m_lastVideoPts >= 0 ? std::max<int64_t>(pts - m_lastVideoPts, 1) : 33;
        m_lastVideoPts = pts;
        if (vpx_codec_encode(&m_vpx, &image, pts, duration, 0, VPX_DL_REALTIME))
            return;
        collectVideoPackets();
    }

    bool ensureH264(IntSize size)
    {
        if (m_h264)
            return true;
        if (m_h264Failed || !webrtc::IsOpenH264EncoderAvailableHaiku() || WelsCreateSVCEncoder(&m_h264) || !m_h264) {
            m_h264 = nullptr;
            m_h264Failed = true;
            return false;
        }
        SEncParamExt parameters;
        m_h264->GetDefaultParams(&parameters);
        parameters.iUsageType = CAMERA_VIDEO_REAL_TIME;
        parameters.iPicWidth = size.width();
        parameters.iPicHeight = size.height();
        parameters.iTargetBitrate = std::max(m_videoBitRate, 100000u);
        parameters.iMaxBitrate = UNSPECIFIED_BIT_RATE;
        parameters.iRCMode = RC_BITRATE_MODE;
        parameters.fMaxFrameRate = m_videoFrameRate;
        parameters.bEnableFrameSkip = false;
        // A key frame every two seconds: fragments and seeking start there.
        parameters.uiIntraPeriod = std::max(static_cast<unsigned>(m_videoFrameRate * 2), 1u);
        parameters.eSpsPpsIdStrategy = CONSTANT_ID;
        parameters.bPrefixNalAddingCtrl = false;
        parameters.iEntropyCodingModeFlag = 0;
        parameters.iMultipleThreadIdc = std::clamp(WTF::numberOfProcessorCores() / 2, 1, 4);
        parameters.iSpatialLayerNum = 1;
        auto& layer = parameters.sSpatialLayers[0];
        layer.iVideoWidth = size.width();
        layer.iVideoHeight = size.height();
        layer.fFrameRate = m_videoFrameRate;
        layer.iSpatialBitrate = parameters.iTargetBitrate;
        layer.iMaxSpatialBitrate = UNSPECIFIED_BIT_RATE;
        layer.uiProfileIdc = PRO_BASELINE;
        layer.sSliceArgument.uiSliceMode = parameters.iMultipleThreadIdc > 1 ? SM_FIXEDSLCNUM_SLICE : SM_SINGLE_SLICE;
        layer.sSliceArgument.uiSliceNum = parameters.iMultipleThreadIdc > 1 ? parameters.iMultipleThreadIdc : 1;
        int format = videoFormatI420;
        if (m_h264->InitializeExt(&parameters) || m_h264->SetOption(ENCODER_OPTION_DATAFORMAT, &format)) {
            WelsDestroySVCEncoder(m_h264);
            m_h264 = nullptr;
            m_h264Failed = true;
            return false;
        }
        return true;
    }

    // One picture to H.264: the NAL units of a frame, each behind its length
    // (the MP4 form); the parameter sets go to the track description.
    void encodeH264(VideoFrameHaiku& picture, Seconds time)
    {
        int64_t pts = time.milliseconds();
        if (pts <= m_lastVideoPts)
            pts = m_lastVideoPts + 1;
        m_lastVideoPts = pts;
        SSourcePicture source { };
        source.iColorFormat = videoFormatI420;
        source.iPicWidth = m_videoSize.width();
        source.iPicHeight = m_videoSize.height();
        source.uiTimeStamp = pts;
        for (unsigned plane = 0; plane < 3; ++plane) {
            source.iStride[plane] = picture.plane(plane).stride;
            source.pData[plane] = picture.plane(plane).data;
        }
        SFrameBSInfo info { };
        if (m_h264->EncodeFrame(&source, &info) != cmResultSuccess || info.eFrameType == videoFrameTypeSkip || info.eFrameType == videoFrameTypeInvalid)
            return;
        Vector<uint8_t> sample;
        for (int index = 0; index < info.iLayerNum; ++index) {
            const SLayerBSInfo& layer = info.sLayerInfo[index];
            const uint8_t* data = layer.pBsBuf;
            for (int nal = 0; nal < layer.iNalCount; ++nal) {
                size_t length = layer.pNalLengthInByte[nal];
                std::span<const uint8_t> unit(data, length);
                data += length;
                // Each unit starts with a 3- or 4-byte start code.
                size_t skip = length >= 4 && !unit[0] && !unit[1] && !unit[2] && unit[3] == 1 ? 4
                    : length >= 3 && !unit[0] && !unit[1] && unit[2] == 1 ? 3 : 0;
                unit = unit.subspan(skip);
                if (unit.empty())
                    continue;
                uint8_t type = unit[0] & 0x1f;
                if (type == 7) {
                    m_sps = Vector<uint8_t>(unit);
                    continue;
                }
                if (type == 8) {
                    m_pps = Vector<uint8_t>(unit);
                    continue;
                }
                uint32_t size = unit.size();
                uint8_t prefix[4] = { uint8_t(size >> 24), uint8_t(size >> 16), uint8_t(size >> 8), uint8_t(size) };
                sample.append(std::span<const uint8_t>(prefix, 4));
                sample.append(unit);
            }
        }
        if (sample.isEmpty())
            return;
        uint64_t timestamp = uint64_t(pts) * 1000000ull;
        m_lastVideoTimestamp = timestamp;
        m_videoPackets.append({ m_videoTrack, timestamp, info.eFrameType == videoFrameTypeIDR, WTF::move(sample) });
        writePackets(false);
    }

    void collectVideoPackets()
    {
        vpx_codec_iter_t iterator = nullptr;
        while (const vpx_codec_cx_pkt_t* packet = vpx_codec_get_cx_data(&m_vpx, &iterator)) {
            if (packet->kind != VPX_CODEC_CX_FRAME_PKT)
                continue;
            uint64_t timestamp = uint64_t(std::max<int64_t>(packet->data.frame.pts, 0)) * 1000000ull;
            Packet output { m_videoTrack, timestamp, (packet->data.frame.flags & VPX_FRAME_IS_KEY) != 0,
                Vector<uint8_t>(std::span<const uint8_t>(static_cast<const uint8_t*>(packet->data.frame.buf), packet->data.frame.sz)) };
            m_lastVideoTimestamp = timestamp;
            m_videoPackets.append(WTF::move(output));
        }
        writePackets(false);
    }

    void encodeAudio(Vector<float>&& samples, unsigned channels, double rate, bool silent, Seconds time)
    {
        if (m_finished || !ensureOpus())
            return;
        if (!m_audioAnchored) {
            // Samples count from the first ones that came (after a pause, from
            // the first ones after it).
            m_audioOrigin = time - Seconds(double(m_audioSamplesEncoded + m_audioFifo.size() / opusChannels) / opusRate);
            m_audioAnchored = true;
        }

        // To 48 kHz stereo, linearly.
        size_t frames = samples.size() / channels;
        double step = rate / opusRate;
        auto sampleAt = [&](size_t frame, unsigned channel) -> float {
            if (silent)
                return 0;
            return samples[frame * channels + std::min(channel, channels - 1)];
        };
        if (rate == opusRate) {
            for (size_t frame = 0; frame < frames; ++frame) {
                for (unsigned channel = 0; channel < opusChannels; ++channel)
                    m_audioFifo.append(sampleAt(frame, channel));
            }
        } else {
            for (; m_resamplePosition < frames; m_resamplePosition += step) {
                size_t index = static_cast<size_t>(m_resamplePosition);
                double fraction = m_resamplePosition - index;
                for (unsigned channel = 0; channel < opusChannels; ++channel) {
                    float current = sampleAt(index, channel);
                    float next = index + 1 < frames ? sampleAt(index + 1, channel) : current;
                    m_audioFifo.append(current + (next - current) * fraction);
                }
            }
            m_resamplePosition -= frames;
        }

        if (!startSegment())
            return;
        encodeAudioFrames(false);
    }

    void encodeAudioFrames(bool flush)
    {
        size_t chunk = opusFrame * opusChannels;
        if (flush && m_audioFifo.size() % chunk)
            m_audioFifo.grow(m_audioFifo.size() + chunk - m_audioFifo.size() % chunk);
        uint8_t packet[4000];
        size_t offset = 0;
        while (m_audioFifo.size() - offset >= chunk) {
            int bytes = opus_encode_float(m_opus, m_audioFifo.span().subspan(offset).data(), opusFrame, packet, sizeof(packet));
            offset += chunk;
            if (bytes <= 0) {
                m_audioSamplesEncoded += opusFrame;
                continue;
            }
            auto timestamp = (m_audioOrigin + Seconds(double(m_audioSamplesEncoded) / opusRate)).nanoseconds();
            m_audioSamplesEncoded += opusFrame;
            uint64_t time = timestamp > 0 ? uint64_t(timestamp) : 0;
            m_lastAudioTimestamp = time;
            m_audioPackets.append({ m_audioTrack, time, true, Vector<uint8_t>(std::span<const uint8_t>(packet, bytes)) });
        }
        if (offset)
            m_audioFifo.removeAt(0, offset);
        writePackets(flush);
    }

    struct Packet {
        uint64_t track { 0 };
        uint64_t timestamp { 0 };
        bool isKey { false };
        Vector<uint8_t> data;
    };

    // Packets go into the file in time order across tracks.
    void writePackets(bool all)
    {
        if (!m_segmentStarted)
            return;
        bool hasVideo = m_videoCodec != VideoCodec::None;
        bool hasAudio = m_audioTrack;
        uint64_t limit = std::numeric_limits<uint64_t>::max();
        if (!all) {
            if (hasVideo)
                limit = std::min(limit, m_lastVideoTimestamp);
            if (hasAudio)
                limit = std::min(limit, m_lastAudioTimestamp);
        }
        while (true) {
            Deque<Packet>* source = nullptr;
            if (!m_videoPackets.isEmpty() && m_videoPackets.first().timestamp <= limit)
                source = &m_videoPackets;
            if (!m_audioPackets.isEmpty() && m_audioPackets.first().timestamp <= limit
                && (!source || m_audioPackets.first().timestamp < source->first().timestamp))
                source = &m_audioPackets;
            if (!source)
                break;
            auto packet = source->takeFirst();
            // A video track starts with a key frame.
            if (packet.track == m_videoTrack && !m_wroteVideoKey && !packet.isKey)
                continue;
            if (packet.track == m_videoTrack)
                m_wroteVideoKey = true;
            uint64_t timestamp = std::max(packet.timestamp, m_lastWrittenTimestamp);
            m_lastWrittenTimestamp = timestamp;
            if (m_container == Container::MP4)
                (packet.track == m_videoTrack ? m_mp4VideoSamples : m_mp4AudioSamples).append({ timestamp, packet.isKey, WTF::move(packet.data) });
            else
                m_segment.AddFrame(packet.data.span().data(), packet.data.size(), packet.track, timestamp, packet.isKey);
            m_latestTime = Seconds::fromNanoseconds(timestamp);
        }
    }

    static constexpr uint32_t mp4VideoTimescale = 90000;

    static uint64_t toTimescale(uint64_t nanoseconds, uint32_t timescale)
    {
        return static_cast<uint64_t>((static_cast<__uint128_t>(nanoseconds) * timescale) / 1000000000ull);
    }

    static void writeMatrix(BoxWriter& box)
    {
        for (uint32_t value : { 0x00010000u, 0u, 0u, 0u, 0x00010000u, 0u, 0u, 0u, 0x40000000u })
            box.u32(value);
    }

    // ftyp and moov: the tracks, their codecs, no samples (they come in
    // fragments, as Safari and Chrome write a recording).
    void writeInitSegment()
    {
        BoxWriter& box = m_mp4;
        size_t ftyp = box.begin("ftyp");
        box.fourcc("isom");
        box.u32(0x200);
        box.fourcc("isom");
        box.fourcc("iso6");
        box.fourcc("iso2");
        if (m_videoTrack)
            box.fourcc("avc1");
        box.fourcc("mp41");
        box.end(ftyp);

        size_t moov = box.begin("moov");
        size_t mvhd = box.beginFull("mvhd", 0, 0);
        box.u32(0);
        box.u32(0);
        box.u32(1000);
        box.u32(0);
        box.u32(0x00010000);
        box.u16(0x0100);
        box.zeros(10);
        writeMatrix(box);
        box.zeros(24);
        box.u32(std::max(m_videoTrack, m_audioTrack) + 1);
        box.end(mvhd);

        auto writeTrack = [&](bool video) {
            uint32_t track = video ? m_videoTrack : m_audioTrack;
            size_t trak = box.begin("trak");
            size_t tkhd = box.beginFull("tkhd", 0, 3);
            box.u32(0);
            box.u32(0);
            box.u32(track);
            box.u32(0);
            box.u32(0);
            box.zeros(8);
            box.u16(0);
            box.u16(0);
            box.u16(video ? 0 : 0x0100);
            box.u16(0);
            writeMatrix(box);
            box.u32(video ? uint32_t(m_videoSize.width()) << 16 : 0);
            box.u32(video ? uint32_t(m_videoSize.height()) << 16 : 0);
            box.end(tkhd);

            size_t mdia = box.begin("mdia");
            size_t mdhd = box.beginFull("mdhd", 0, 0);
            box.u32(0);
            box.u32(0);
            box.u32(video ? mp4VideoTimescale : opusRate);
            box.u32(0);
            box.u16(0x55c4); // "und"
            box.u16(0);
            box.end(mdhd);
            size_t hdlr = box.beginFull("hdlr", 0, 0);
            box.u32(0);
            box.fourcc(video ? "vide" : "soun");
            box.zeros(12);
            const char* name = video ? "VideoHandler" : "SoundHandler";
            box.bytes({ reinterpret_cast<const uint8_t*>(name), strlen(name) + 1 });
            box.end(hdlr);

            size_t minf = box.begin("minf");
            if (video) {
                size_t vmhd = box.beginFull("vmhd", 0, 1);
                box.zeros(8);
                box.end(vmhd);
            } else {
                size_t smhd = box.beginFull("smhd", 0, 0);
                box.zeros(4);
                box.end(smhd);
            }
            size_t dinf = box.begin("dinf");
            size_t dref = box.beginFull("dref", 0, 0);
            box.u32(1);
            size_t url = box.beginFull("url ", 0, 1);
            box.end(url);
            box.end(dref);
            box.end(dinf);

            size_t stbl = box.begin("stbl");
            size_t stsd = box.beginFull("stsd", 0, 0);
            box.u32(1);
            if (video) {
                size_t avc1 = box.begin("avc1");
                box.zeros(6);
                box.u16(1);
                box.zeros(16);
                box.u16(m_videoSize.width());
                box.u16(m_videoSize.height());
                box.u32(0x00480000);
                box.u32(0x00480000);
                box.u32(0);
                box.u16(1);
                box.zeros(32);
                box.u16(0x0018);
                box.u16(0xffff);
                size_t avcC = box.begin("avcC");
                box.u8(1);
                box.u8(m_sps.size() > 1 ? m_sps[1] : 66);
                box.u8(m_sps.size() > 2 ? m_sps[2] : 0);
                box.u8(m_sps.size() > 3 ? m_sps[3] : 31);
                box.u8(0xff); // 4-byte lengths
                box.u8(0xe1); // one SPS
                box.u16(m_sps.size());
                box.bytes(m_sps.span());
                box.u8(1);
                box.u16(m_pps.size());
                box.bytes(m_pps.span());
                box.end(avcC);
                box.end(avc1);
            } else {
                // Opus in ISO BMFF (opus-codec.org/docs/opus_in_isobmff.html).
                size_t opus = box.begin("Opus");
                box.zeros(6);
                box.u16(1);
                box.zeros(8);
                box.u16(opusChannels);
                box.u16(16);
                box.u16(0);
                box.u16(0);
                box.u32(opusRate << 16);
                size_t dOps = box.begin("dOps");
                box.u8(0);
                box.u8(opusChannels);
                box.u16(m_opusPreSkip);
                box.u32(opusRate);
                box.u16(0);
                box.u8(0);
                box.end(dOps);
                box.end(opus);
            }
            box.end(stsd);
            for (const char* empty : { "stts", "stsc", "stco" }) {
                size_t table = box.beginFull(empty, 0, 0);
                box.u32(0);
                box.end(table);
            }
            size_t stsz = box.beginFull("stsz", 0, 0);
            box.u32(0);
            box.u32(0);
            box.end(stsz);
            box.end(stbl);
            box.end(minf);
            box.end(mdia);
            box.end(trak);
        };
        if (m_videoTrack)
            writeTrack(true);
        if (m_audioTrack)
            writeTrack(false);

        size_t mvex = box.begin("mvex");
        for (uint32_t track : { uint32_t(m_videoTrack), uint32_t(m_audioTrack) }) {
            if (!track)
                continue;
            size_t trex = box.beginFull("trex", 0, 0);
            box.u32(track);
            box.u32(1);
            box.u32(0);
            box.u32(0);
            box.u32(0);
            box.end(trex);
        }
        box.end(mvex);
        box.end(moov);
    }

    // The samples so far as one fragment (moof + mdat). The last sample of a
    // track waits for the next fragment, which tells its duration, unless
    // this is the end.
    void writeFragment(bool final)
    {
        if (!m_segmentStarted || (m_videoTrack && (m_sps.isEmpty() || m_pps.isEmpty())))
            return;
        size_t videoCount = final ? m_mp4VideoSamples.size() : (m_mp4VideoSamples.isEmpty() ? 0 : m_mp4VideoSamples.size() - 1);
        size_t audioCount = final ? m_mp4AudioSamples.size() : (m_mp4AudioSamples.isEmpty() ? 0 : m_mp4AudioSamples.size() - 1);
        if (!videoCount && !audioCount)
            return;
        if (!std::exchange(m_mp4InitWritten, true))
            writeInitSegment();

        struct Run {
            uint32_t track { 0 };
            uint64_t decodeTime { 0 };
            Vector<uint32_t> durations;
            Vector<Sample> samples;
            size_t dataOffsetAt { 0 };
            size_t bytes { 0 };
        };
        Vector<Run> runs;
        if (videoCount) {
            Run run;
            run.track = m_videoTrack;
            if (!std::exchange(m_mp4VideoTimeStarted, true))
                m_mp4VideoDecodeTime = toTimescale(m_mp4VideoSamples[0].timestamp, mp4VideoTimescale);
            run.decodeTime = m_mp4VideoDecodeTime;
            uint32_t fallback = m_mp4LastVideoDuration ? m_mp4LastVideoDuration : static_cast<uint32_t>(mp4VideoTimescale / m_videoFrameRate);
            for (size_t index = 0; index < videoCount; ++index) {
                uint32_t duration = fallback;
                if (index + 1 < m_mp4VideoSamples.size()) {
                    uint64_t next = toTimescale(m_mp4VideoSamples[index + 1].timestamp, mp4VideoTimescale);
                    uint64_t current = m_mp4VideoDecodeTime;
                    duration = next > current ? static_cast<uint32_t>(std::min<uint64_t>(next - current, mp4VideoTimescale * 10)) : 1;
                }
                m_mp4LastVideoDuration = duration;
                m_mp4VideoDecodeTime += duration;
                run.durations.append(duration);
            }
            for (size_t index = 0; index < videoCount; ++index)
                run.samples.append(WTF::move(m_mp4VideoSamples[index]));
            m_mp4VideoSamples.removeAt(0, videoCount);
            runs.append(WTF::move(run));
        }
        if (audioCount) {
            Run run;
            run.track = m_audioTrack;
            if (!std::exchange(m_mp4AudioTimeStarted, true))
                m_mp4AudioDecodeTime = toTimescale(m_mp4AudioSamples[0].timestamp, opusRate);
            run.decodeTime = m_mp4AudioDecodeTime;
            for (size_t index = 0; index < audioCount; ++index)
                run.durations.append(opusFrame);
            m_mp4AudioDecodeTime += uint64_t(opusFrame) * audioCount;
            for (size_t index = 0; index < audioCount; ++index)
                run.samples.append(WTF::move(m_mp4AudioSamples[index]));
            m_mp4AudioSamples.removeAt(0, audioCount);
            runs.append(WTF::move(run));
        }

        BoxWriter& box = m_mp4;
        size_t moof = box.begin("moof");
        size_t mfhd = box.beginFull("mfhd", 0, 0);
        box.u32(++m_mp4Sequence);
        box.end(mfhd);
        for (auto& run : runs) {
            size_t traf = box.begin("traf");
            size_t tfhd = box.beginFull("tfhd", 0, 0x020000); // default-base-is-moof
            box.u32(run.track);
            box.end(tfhd);
            size_t tfdt = box.beginFull("tfdt", 1, 0);
            box.u64(run.decodeTime);
            box.end(tfdt);
            // Data offset, and each sample's duration, size and flags.
            size_t trun = box.beginFull("trun", 0, 0x000001 | 0x000100 | 0x000200 | 0x000400);
            box.u32(run.samples.size());
            run.dataOffsetAt = box.size();
            box.u32(0);
            for (size_t index = 0; index < run.samples.size(); ++index) {
                auto& sample = run.samples[index];
                box.u32(run.durations[index]);
                box.u32(sample.data.size());
                // A key frame depends on nothing; other video frames are not
                // sync samples. Every Opus packet stands alone.
                bool sync = run.track == m_audioTrack || sample.isKey;
                box.u32(sync ? 0x02000000 : 0x01010000);
                run.bytes += sample.data.size();
            }
            box.end(trun);
            box.end(traf);
        }
        box.end(moof);
        size_t moofSize = box.size() - moof;
        size_t offset = moofSize + 8;
        size_t mdatSize = 8;
        for (auto& run : runs) {
            box.patch32(run.dataOffsetAt, offset);
            offset += run.bytes;
            mdatSize += run.bytes;
        }
        box.u32(mdatSize);
        box.fourcc("mdat");
        for (auto& run : runs) {
            for (auto& sample : run.samples)
                box.bytes(sample.data.span());
        }
    }

    void finish()
    {
        if (m_finished)
            return;
        m_finished = true;
        if (m_vpxReady) {
            vpx_codec_encode(&m_vpx, nullptr, -1, 1, 0, VPX_DL_REALTIME);
            collectVideoPackets();
        }
        if (m_opus && m_segmentStarted)
            encodeAudioFrames(true);
        if (!m_segmentStarted && m_videoCodec == VideoCodec::None && m_hasAudio)
            startSegment();
        writePackets(true);
        if (m_container == Container::MP4)
            writeFragment(true);
        else if (m_segmentStarted)
            m_segment.Finalize();
    }

    const Ref<WorkQueue> m_queue;
    const Container m_container;
    const VideoCodec m_videoCodec;
    const bool m_hasAudio;
    const unsigned m_videoBitRate;
    const unsigned m_audioBitRate;
    const double m_videoFrameRate;
    std::atomic<unsigned> m_queuedVideoFrames { 0 };

    Lock m_timeLock;
    std::optional<MonotonicTime> m_start WTF_GUARDED_BY_LOCK(m_timeLock);
    std::optional<MonotonicTime> m_pausedAt WTF_GUARDED_BY_LOCK(m_timeLock);
    Seconds m_pausedDuration WTF_GUARDED_BY_LOCK(m_timeLock);
    bool m_stopped WTF_GUARDED_BY_LOCK(m_timeLock) { false };

    // Work queue.
    WebMWriter m_writer;
    mkvmuxer::Segment m_segment;
    bool m_segmentStarted { false };
    bool m_finished { false };
    uint64_t m_videoTrack { 0 };
    uint64_t m_audioTrack { 0 };
    IntSize m_videoSize;
    vpx_codec_ctx_t m_vpx { };
    bool m_vpxReady { false };
    ISVCEncoder* m_h264 { nullptr };
    bool m_h264Failed { false };
    Vector<uint8_t> m_sps;
    Vector<uint8_t> m_pps;
    // MP4: samples written into the next fragment.
    struct Sample {
        uint64_t timestamp { 0 };
        bool isKey { false };
        Vector<uint8_t> data;
    };
    Vector<Sample> m_mp4VideoSamples;
    Vector<Sample> m_mp4AudioSamples;
    BoxWriter m_mp4;
    bool m_mp4InitWritten { false };
    uint32_t m_mp4Sequence { 0 };
    uint64_t m_mp4VideoDecodeTime { 0 };
    uint64_t m_mp4AudioDecodeTime { 0 };
    bool m_mp4VideoTimeStarted { false };
    bool m_mp4AudioTimeStarted { false };
    uint32_t m_mp4LastVideoDuration { 0 };
    int64_t m_lastVideoPts { -1 };
    OpusEncoder* m_opus { nullptr };
    unsigned m_opusPreSkip { 0 };
    Vector<float> m_audioFifo;
    double m_resamplePosition { 0 };
    bool m_audioAnchored { false };
    Seconds m_audioOrigin;
    uint64_t m_audioSamplesEncoded { 0 };
    Deque<Packet> m_videoPackets;
    Deque<Packet> m_audioPackets;
    uint64_t m_lastVideoTimestamp { 0 };
    uint64_t m_lastAudioTimestamp { 0 };
    uint64_t m_lastWrittenTimestamp { 0 };
    bool m_wroteVideoKey { false };
    Seconds m_latestTime;
    double m_lastFetchTime { 0 };
};

WTF_MAKE_TZONE_ALLOCATED_IMPL(MediaRecorderPrivateHaiku);

struct RecorderConfiguration {
    Container container { Container::WebM };
    VideoCodec videoCodec { VideoCodec::None };
    bool hasAudio { false };
    String mimeType;
};

static std::optional<RecorderConfiguration> configurationFor(const ContentType& contentType, bool hasVideo, bool hasAudio)
{
    auto container = contentType.containerType().convertToASCIILowercase();
    if (!container.isEmpty() && container != "video/webm"_s && container != "audio/webm"_s && container != "video/mp4"_s && container != "audio/mp4"_s)
        return std::nullopt;
    if (container == "audio/webm"_s || container == "audio/mp4"_s)
        hasVideo = false;
    bool mp4 = container.endsWith("/mp4"_s);
    // MP4 video is H.264 from OpenH264, which air/OS ships; without it
    // there is no MP4 video.
    if (mp4 && hasVideo && !webrtc::IsOpenH264EncoderAvailableHaiku())
        return std::nullopt;

    RecorderConfiguration configuration;
    configuration.container = mp4 ? Container::MP4 : Container::WebM;
    configuration.videoCodec = hasVideo ? (mp4 ? VideoCodec::H264 : VideoCodec::VP8) : VideoCodec::None;
    configuration.hasAudio = hasAudio;
    bool askedForAudio = false;
    for (auto& codec : contentType.codecs()) {
        auto name = codec.convertToASCIILowercase();
        if (!mp4 && (name == "vp8"_s || name == "vp8.0"_s))
            configuration.videoCodec = hasVideo ? VideoCodec::VP8 : VideoCodec::None;
        else if (!mp4 && (name == "vp9"_s || name.startsWith("vp09"_s) || name == "vp9.0"_s))
            configuration.videoCodec = hasVideo ? VideoCodec::VP9 : VideoCodec::None;
        else if (mp4 && (name.startsWith("avc1"_s) || name == "h264"_s))
            configuration.videoCodec = hasVideo ? VideoCodec::H264 : VideoCodec::None;
        else if (name == "opus"_s)
            askedForAudio = true;
        else
            return std::nullopt;
    }
    UNUSED_PARAM(askedForAudio);

    StringBuilder codecs;
    if (configuration.videoCodec == VideoCodec::VP8)
        codecs.append("vp8"_s);
    else if (configuration.videoCodec == VideoCodec::VP9)
        codecs.append("vp9"_s);
    else if (configuration.videoCodec == VideoCodec::H264)
        codecs.append("avc1.42E01F"_s); // Constrained Baseline
    if (configuration.hasAudio)
        codecs.append(codecs.isEmpty() ? ""_s : ","_s, "opus"_s);
    auto type = configuration.videoCodec != VideoCodec::None ? (mp4 ? "video/mp4"_s : "video/webm"_s) : (mp4 ? "audio/mp4"_s : "audio/webm"_s);
    configuration.mimeType = makeString(type, codecs.isEmpty() ? ""_s : "; codecs="_s, codecs.toString());
    return configuration;
}

bool MediaRecorderPrivateHaiku::isTypeSupported(const ContentType& contentType)
{
    return !!configurationFor(contentType, true, true);
}

std::unique_ptr<MediaRecorderPrivateHaiku> MediaRecorderPrivateHaiku::create(MediaStreamPrivate& stream, const MediaRecorderPrivateOptions& options)
{
    auto tracks = selectTracks(stream);
    auto configuration = configurationFor(ContentType(options.mimeType), !!tracks.videoTrack, !!tracks.audioTrack);
    if (!configuration || (configuration->videoCodec == VideoCodec::None && !configuration->hasAudio))
        return nullptr;
    auto bitRates = computeBitRates(options, &stream);
    double frameRate = 0;
    if (RefPtr videoTrack = tracks.videoTrack.get())
        frameRate = videoTrack->settings().frameRate();
    auto recorder = HaikuWebMRecorder::create(configuration->container, configuration->videoCodec, configuration->hasAudio, bitRates.video, bitRates.audio, frameRate);
    auto result = makeUnique<MediaRecorderPrivateHaiku>(stream, options, WTF::move(recorder));
    result->m_mimeType = configuration->mimeType;
    return result;
}

MediaRecorderPrivateHaiku::MediaRecorderPrivateHaiku(MediaStreamPrivate& stream, const MediaRecorderPrivateOptions&, Ref<HaikuWebMRecorder>&& recorder)
    : m_recorder(WTF::move(recorder))
{
    auto tracks = selectTracks(stream);
    if (RefPtr audioTrack = tracks.audioTrack.get())
        setAudioSource(&audioTrack->source());
    if (RefPtr videoTrack = tracks.videoTrack.get())
        setVideoSource(&videoTrack->source());
}

MediaRecorderPrivateHaiku::~MediaRecorderPrivateHaiku()
{
    setAudioSource(nullptr);
    setVideoSource(nullptr);
}

String MediaRecorderPrivateHaiku::mimeType() const
{
    return m_mimeType;
}

void MediaRecorderPrivateHaiku::startRecording(StartRecordingCallback&& callback)
{
    m_recorder->start();
    callback(String(m_mimeType), 0, 0);
}

void MediaRecorderPrivateHaiku::stopRecording(CompletionHandler<void()>&& completionHandler)
{
    setAudioSource(nullptr);
    setVideoSource(nullptr);
    m_recorder->stop(WTF::move(completionHandler));
}

void MediaRecorderPrivateHaiku::pauseRecording(CompletionHandler<void()>&& completionHandler)
{
    m_recorder->pause();
    completionHandler();
}

void MediaRecorderPrivateHaiku::resumeRecording(CompletionHandler<void()>&& completionHandler)
{
    m_recorder->resume();
    completionHandler();
}

void MediaRecorderPrivateHaiku::fetchData(FetchDataCallback&& completionHandler)
{
    m_recorder->fetch([completionHandler = WTF::move(completionHandler), mimeType = m_mimeType](Ref<FragmentedSharedBuffer>&& data, double timecode) mutable {
        completionHandler(WTF::move(data), mimeType, timecode);
    });
}

void MediaRecorderPrivateHaiku::videoFrameAvailable(VideoFrame& frame, VideoFrameTimeMetadata)
{
    m_recorder->appendVideo(downcast<VideoFrameHaiku>(frame), shouldMuteVideo());
}

void MediaRecorderPrivateHaiku::audioSamplesAvailable(const MediaTime&, const PlatformAudioData& data, const AudioStreamDescription& description, size_t frameCount)
{
    if (!is<HaikuAudioData>(data))
        return;
    auto& audio = downcast<HaikuAudioData>(data);
    frameCount = std::min(frameCount, audio.frameCount());
    m_recorder->appendAudio(audio.samples().first(frameCount * audio.channelCount()), audio.channelCount(), description.sampleRate(), shouldMuteAudio());
}

} // namespace WebCore

#endif
