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
#include <wtf/JSONValues.h>
#include "MediaPlayerPrivateHaikuMSE.h"

#include "MediaDecoderSelectionHaiku.h"

#if ENABLE(MEDIA_SOURCE)

#include "AudioTrackPrivate.h"
#include "AV1Utilities.h"
#include "VP9Utilities.h"
#include "ColorSpace.h"
#include "ContentType.h"
#if ENABLE(ENCRYPTED_MEDIA)
#include "CDMClearKey.h"
#include "CDMProxyHaiku.h"
#include <openssl/crypto.h>
#include <JavaScriptCore/ArrayBuffer.h>
#endif
#include "GraphicsContext.h"
#include "HEVCUtilities.h"
#include "Logging.h"
#include "MediaDescription.h"
#include "MediaSourcePrivateClient.h"
#include "NativeImage.h"
#include "PlatformTimeRanges.h"
#include "SharedBuffer.h"
#include "VideoTrackPrivate.h"
#include "VideoFrameMetadata.h"
#include "VideoPresentationTimelineHaiku.h"
#include <span>
#include <wtf/Condition.h>
#include <wtf/MainThread.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/Scope.h>
#include <wtf/Threading.h>
#include <wtf/WallTime.h>
#include <wtf/text/StringView.h>
#include <wtf/text/MakeString.h>

#if USE(COORDINATED_GRAPHICS) && USE(TEXTURE_MAPPER) && USE(SKIA)
#include "CoordinatedPlatformLayerBufferNativeImage.h"
#include "CoordinatedPlatformLayerBufferPlanesHaiku.h"
#include "CoordinatedPlatformLayerBufferProxy.h"
#define HAIKU_MSE_COMPOSITED_VIDEO 1
#endif

#if USE(SKIA)
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <skia/core/SkColorSpace.h>
#include <skia/core/SkData.h>
#include <skia/core/SkImage.h>
#include <skia/core/SkPixmap.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END
#endif

#include <MediaDecoder.h>
#include <MediaDefs.h>
#include <MediaFormats.h>
#include <MediaRoster.h>
#include <OS.h>
#include <SoundPlayer.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

namespace WebCore {

// FFmpeg's codec numbers, which Haiku's Media Kit uses to describe encoded
// streams (B_MISC_FORMAT_FAMILY, file format 'ffmp'). The NVDEC add-on
// registers itself for H.264 under the same description.
static constexpr uint32 ffmpegCodecH264 = 27;
static constexpr uint32 ffmpegCodecHEVC = 173;
static constexpr uint32 ffmpegCodecAAC = 86018;
static constexpr uint32 ffmpegCodecAC3 = 86019;
static constexpr uint32 ffmpegCodecEAC3 = 86056;
static constexpr uint32 ffmpegCodecMP1 = 86058;
static constexpr uint32 ffmpegCodecMP2 = 86016;
static constexpr uint32 ffmpegCodecMP3 = 86017;
static constexpr uint32 ffmpegCodecVP8 = 139;
static constexpr uint32 ffmpegCodecVP9 = 167;
static constexpr uint32 ffmpegCodecAV1 = 226;

// Where software decoders' picture times come from. The installed decoders
// keep each chunk's time now (air/OS from 21 October: H.264 with B-frames,
// HEVC 8 and 10 bits, AV1, through the end of the stream), so by default the
// container's times are used only until the first pictures show the
// decoder's are the same, and kept for that decoder where they are not (an
// older system). Once a codec's decoder has kept them, later decoders of it
// are trusted from the start: after a seek to an HEVC CRA picture the
// decoder rightly skips its leading (RASL) pictures, whose container times
// would otherwise label the pictures that follow, 4 frames early in a test
// stream. SUMMIT_MSE_CONTAINER_TIMESTAMPS=1 always uses the container's (as
// before 30 October), =0 trusts the decoder from the first picture.
enum class ContainerTimestampsHaiku { UntilVerified, Always, Never };
static constexpr unsigned timelineChecks = 8;
// The codecs (bits by ffmpegCodecTimestampBit()) whose decoder kept them.
static std::atomic<unsigned> s_decodersKeepingTimestamps;
static unsigned ffmpegCodecTimestampBit(uint32 codec)
{
    return codec == ffmpegCodecH264 ? 1 : codec == ffmpegCodecHEVC ? 2 : codec == ffmpegCodecAV1 ? 4 : 0;
}
static ContainerTimestampsHaiku containerTimestampsModeHaiku()
{
    static const ContainerTimestampsHaiku mode = [] {
        const char* value = getenv("SUMMIT_MSE_CONTAINER_TIMESTAMPS");
        if (value && !std::strcmp(value, "1"))
            return ContainerTimestampsHaiku::Always;
        if (value && !std::strcmp(value, "0"))
            return ContainerTimestampsHaiku::Never;
        return ContainerTimestampsHaiku::UntilVerified;
    }();
    return mode;
}
static constexpr uint32 ffmpegCodecVorbis = 86021;
static constexpr uint32 ffmpegCodecOpus = 86076;

static bool mseTraceEnabled()
{
    static bool enabled = [] {
        const char* value = std::getenv("SUMMIT_MSE_TRACE");
        return value && value[0] == '1' && !value[1];
    }();
    return enabled;
}

#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
// Pictures that come in planes go to the compositor as they are;
// SUMMIT_VIDEO_PLANES=0 converts them to RGB here instead.
static bool sendPlanesHaiku()
{
    static const bool sendPlanes = [] {
        const char* value = std::getenv("SUMMIT_VIDEO_PLANES");
        return !value || std::strcmp(value, "0");
    }();
    return sendPlanes;
}
#endif

#define MSE_TRACE(...) do { if (mseTraceEnabled()) { std::fprintf(stderr, "Summit MSE: [%.3f] ", system_time() / 1000000.0); std::fprintf(stderr, __VA_ARGS__); } } while (0)

static int64_t toMicroseconds(const MediaTime& time)
{
    if (!time.isValid())
        return 0;
    if (time.isPositiveInfinite())
        return INT64_MAX;
    if (time.isNegativeInfinite())
        return INT64_MIN;
    return time.toMicroseconds();
}

static MediaTime fromMicroseconds(int64_t microseconds)
{
    return MediaTime(microseconds, 1000000);
}

// #pragma mark - Samples

MediaSampleHaiku::MediaSampleHaiku(Ref<HaikuSampleData>&& data, Ref<HaikuTrackConfiguration>&& configuration, TrackID trackID,
    const MediaTime& presentationTime, const MediaTime& decodeTime, const MediaTime& duration, SampleFlags flags, const MediaTime& trimStart, const MediaTime& trimEnd)
    : m_data(WTF::move(data))
    , m_configuration(WTF::move(configuration))
    , m_trackID(trackID)
    , m_presentationTime(presentationTime)
    , m_decodeTime(decodeTime)
    , m_duration(duration)
    , m_flags(flags)
    , m_trimStart(trimStart)
    , m_trimEnd(trimEnd)
{
}

FloatSize MediaSampleHaiku::presentationSize() const
{
    auto& info = m_configuration->info;
    return FloatSize(info.width, info.height);
}

void MediaSampleHaiku::offsetTimestampsBy(const MediaTime& offset)
{
    m_presentationTime += offset;
    m_decodeTime += offset;
}

void MediaSampleHaiku::setTimestamps(const MediaTime& presentationTime, const MediaTime& decodeTime)
{
    m_presentationTime = presentationTime;
    m_decodeTime = decodeTime;
}

Ref<MediaSample> MediaSampleHaiku::createNonDisplayingCopy() const
{
    return create(m_data.copyRef(), m_configuration.copyRef(), m_trackID, m_presentationTime, m_decodeTime, m_duration,
        SampleFlags(m_flags | IsNonDisplaying), m_trimStart, m_trimEnd);
}

Ref<MediaSample> MediaSampleHaiku::createCopyWithAdjustedStartTime(const MediaTime& offset) const
{
    MediaTime clamped = std::max(MediaTime::zeroTime(), std::min(offset, m_duration));
    return create(m_data.copyRef(), m_configuration.copyRef(), m_trackID, m_presentationTime + clamped, m_decodeTime + clamped,
        m_duration - clamped, m_flags, m_trimStart + clamped, m_trimEnd);
}

bool MediaSampleHaiku::isDivisable() const
{
    return m_configuration->info.packetTimedAudio;
}

std::pair<RefPtr<MediaSample>, RefPtr<MediaSample>> MediaSampleHaiku::divide(const MediaTime& time, UseEndTime)
{
    if (time <= m_presentationTime)
        return { nullptr, this };
    if (time >= m_presentationTime + m_duration)
        return { this, nullptr };
    auto offset = time - m_presentationTime;
    return {
        create(m_data.copyRef(), m_configuration.copyRef(), m_trackID, m_presentationTime, m_decodeTime, offset,
            m_flags, m_trimStart, m_trimEnd + m_duration - offset),
        create(m_data.copyRef(), m_configuration.copyRef(), m_trackID, time, m_decodeTime + offset, m_duration - offset,
            m_flags, m_trimStart + offset, m_trimEnd)
    };
}

// #pragma mark - Clock

int64_t HaikuMSEClock::now() const
{
    Locker locker { m_lock };
    return timeAt(system_time());
}

int64_t HaikuMSEClock::timeAt(int64_t systemTime) const
{
    if (!m_running)
        return m_base;
    return clampTo<int64_t>(m_base + (systemTime - m_startedAt) * m_rate.load());
}

void HaikuMSEClock::start()
{
    Locker locker { m_lock };
    if (m_running)
        return;
    m_startedAt = system_time();
    m_running = true;
}

void HaikuMSEClock::stop()
{
    Locker locker { m_lock };
    if (!m_running)
        return;
    m_base = timeAt(system_time());
    m_running = false;
}

void HaikuMSEClock::set(int64_t mediaTime)
{
    Locker locker { m_lock };
    m_base = mediaTime;
    m_startedAt = system_time();
}

void HaikuMSEClock::setRate(double rate)
{
    Locker locker { m_lock };
    auto now = system_time();
    m_base = timeAt(now);
    m_startedAt = now;
    m_rate = rate;
}

// #pragma mark - Tracks

namespace {

class MediaDescriptionHaiku final : public MediaDescription {
public:
    static Ref<MediaDescriptionHaiku> create(const SummitMP4::TrackInfo& info)
    {
        return adoptRef(*new MediaDescriptionHaiku(info));
    }

    bool isVideo() const final { return m_kind == SummitMP4::TrackInfo::Kind::Video; }
    bool isAudio() const final { return m_kind == SummitMP4::TrackInfo::Kind::Audio; }
    bool isText() const final { return false; }

private:
    explicit MediaDescriptionHaiku(const SummitMP4::TrackInfo& info)
        : MediaDescription(String::fromLatin1(info.codec.c_str()))
        , m_kind(info.kind)
    {
    }
    SummitMP4::TrackInfo::Kind m_kind;
};

class VideoTrackPrivateHaiku final : public VideoTrackPrivate {
public:
    static Ref<VideoTrackPrivateHaiku> create(TrackID trackID) { return adoptRef(*new VideoTrackPrivateHaiku(trackID)); }
    TrackID id() const final { return m_trackID; }

private:
    explicit VideoTrackPrivateHaiku(TrackID trackID)
        : m_trackID(trackID)
    {
    }
    TrackID m_trackID;
};

class AudioTrackPrivateHaiku final : public AudioTrackPrivate {
public:
    static Ref<AudioTrackPrivateHaiku> create(TrackID trackID) { return adoptRef(*new AudioTrackPrivateHaiku(trackID)); }
    TrackID id() const final { return m_trackID; }

private:
    explicit AudioTrackPrivateHaiku(TrackID trackID)
        : m_trackID(trackID)
    {
    }
    TrackID m_trackID;
};

// A Media Kit decoder fed from memory instead of from a BMediaTrack.
class HaikuChunkDecoder final : public BMediaDecoder {
public:
    using Provider = Function<status_t(const void**, size_t*, media_header*)>;
    explicit HaikuChunkDecoder(Provider&& provider)
        : m_provider(WTF::move(provider))
    {
    }

protected:
    status_t GetNextChunk(const void** data, size_t* size, media_header* header) final { return m_provider(data, size, header); }

private:
    Provider m_provider;
};

bool makeEncodedFormat(uint32 codec, bool video, media_format& format)
{
    media_format_description description;
    description.family = B_MISC_FORMAT_FAMILY;
    description.u.misc.file_format = 'ffmp';
    description.u.misc.codec = codec;

    format = media_format();
    format.type = video ? B_MEDIA_ENCODED_VIDEO : B_MEDIA_ENCODED_AUDIO;
    BMediaFormats formats;
    if (formats.InitCheck() != B_OK)
        return false;
    // Use the format the decoder add-ons registered. MakeFormatFor() with this
    // one description registers a separate encoding that no decoder claims,
    // and BMediaDecoder::SetTo() then fails with B_ENTRY_NOT_FOUND.
    if (formats.GetFormatFor(description, &format) == B_OK)
        return true;
    return formats.MakeFormatFor(&description, 1, &format) == B_OK;
}

bool sameDecoding(const SummitMP4::TrackInfo& a, const SummitMP4::TrackInfo& b)
{
    return a.kind == b.kind && a.codec == b.codec && a.timescale == b.timescale && a.width == b.width && a.height == b.height
        && a.channels == b.channels && a.sampleRate == b.sampleRate && a.codecConfig == b.codecConfig
        && a.objectTypeIndication == b.objectTypeIndication && a.seekPreRoll == b.seekPreRoll && a.packetTimedAudio == b.packetTimedAudio;
}

bool isH264(const std::string& codec) { return codec == "avc1" || codec == "avc3"; }

// Whether no other picture refers to this H.264 sample: each of its slices has
// nal_ref_idc 0 (an IDR slice never has). Such a picture before a seek target
// need not be decoded at all, as FFmpeg's AVDISCARD_NONREF does. |lengthSize|
// is the NAL length field's size from the avcC record.
bool isDisposableH264(std::span<const uint8_t> sample, unsigned lengthSize)
{
    if (lengthSize < 1 || lengthSize > 4)
        return false;
    bool sawSlice = false;
    size_t offset = 0;
    while (offset + lengthSize < sample.size()) {
        size_t length = 0;
        for (unsigned i = 0; i < lengthSize; ++i)
            length = (length << 8) | sample[offset + i];
        offset += lengthSize;
        if (!length || length > sample.size() - offset)
            return false;
        uint8_t header = sample[offset];
        unsigned type = header & 0x1f;
        if (type == 5)
            return false;
        if (type == 1) {
            if (header & 0x60)
                return false;
            sawSlice = true;
        }
        offset += length;
    }
    return sawSlice;
}

// SUMMIT_MSE_SKIP_DISPOSABLE=0 decodes every picture before a seek target.
bool skipDisposableBeforeTarget()
{
    static const bool enabled = [] {
        const char* value = std::getenv("SUMMIT_MSE_SKIP_DISPOSABLE");
        return !value || std::strcmp(value, "0");
    }();
    return enabled;
}
bool isAAC(const SummitMP4::TrackInfo& info) { return info.codec == "mp4a" && (info.objectTypeIndication == 0x40 || info.objectTypeIndication == 0x67); }

} // namespace

#if ENABLE(ENCRYPTED_MEDIA)
// One media element's CDM. Decoder threads only receive a copied, currently
// usable key; they cannot retain a session's mutable key-store entries.
class HaikuCencDecryptionContext final : public ThreadSafeRefCounted<HaikuCencDecryptionContext> {
public:
    static Ref<HaikuCencDecryptionContext> create() { return adoptRef(*new HaikuCencDecryptionContext); }
    void setProxy(RefPtr<CDMProxyHaiku>&& proxy)
    {
        Locker locker { m_lock };
        m_proxy = WTF::move(proxy);
    }
    std::optional<std::array<uint8_t, 16>> key(const std::array<uint8_t, 16>& id) const
    {
        Locker locker { m_lock };
        return m_proxy ? m_proxy->key(id) : std::nullopt;
    }
private:
    mutable Lock m_lock;
    RefPtr<CDMProxyHaiku> m_proxy WTF_GUARDED_BY_LOCK(m_lock);
};
#endif

// #pragma mark - Sample queue shared by both renderers

class HaikuMSESampleQueue {
public:
    HaikuMSESampleQueue(size_t capacity, MediaPlayerPrivateHaikuMSE& player)
        : m_capacity(capacity)
        , m_weakPlayer(player)
#if ENABLE(ENCRYPTED_MEDIA)
        , m_decryptionContext(player.decryptionContext())
        , m_keyStateChanged([weakPlayer = WeakPtr { player }] {
            callOnMainThread([weakPlayer] {
                if (RefPtr player = weakPlayer.get()) player->encryptionStateChanged();
            });
        })
#endif
    {
    }

#if ENABLE(ENCRYPTED_MEDIA)
    bool waitingForKey() const { return m_waitingForKey; }
    bool decryptionFailed() const { return m_decryptionFailed; }
    void setWaitingForKey(bool waiting)
    {
        if (m_waitingForKey.exchange(waiting) != waiting) m_keyStateChanged();
    }
#endif

    void enqueue(Ref<MediaSampleHaiku>&& sample)
    {
        Locker locker { m_lock };
        m_endOfStream = false;
        m_samples.append(WTF::move(sample));
        m_condition.notifyAll();
    }

    bool isReadyForMore(bool notifyDash)
    {
        Locker locker { m_lock };
        if (m_samples.size() < m_capacity)
            return true;
        if (notifyDash)
            m_notifyDash = true;
        return false;
    }

    void requestReadyNotification(ThreadSafeWeakPtr<SourceBufferPrivateHaiku>&& buffer, TrackID trackID)
    {
        Locker locker { m_lock };
        m_notify = WTF::move(buffer);
        m_notifyTrackID = trackID;
        m_wantsNotification = true;
    }

    // Returns the new generation.
    unsigned flush()
    {
        Locker locker { m_lock };
        m_samples.clear();
        m_notifyDash = false;
#if ENABLE(ENCRYPTED_MEDIA)
        setWaitingForKey(false);
        m_decryptionFailed = false;
#endif
        m_endOfStream = false;
        ++m_generation;
        m_condition.notifyAll();
        return m_generation;
    }

    void setEndOfStream()
    {
        Locker locker { m_lock };
        m_endOfStream = true;
        m_condition.notifyAll();
    }

    void abort()
    {
        Locker locker { m_lock };
        m_aborted = true;
#if ENABLE(ENCRYPTED_MEDIA)
        setWaitingForKey(false);
#endif
        m_condition.notifyAll();
    }

    bool aborted() const { return m_aborted; }
    unsigned generation() const { return m_generation; }

    // Waits for a sample; returns its configuration, or null on abort.
    RefPtr<const HaikuTrackConfiguration> waitForSample(unsigned& generation)
    {
        Locker locker { m_lock };
        while (!m_aborted && m_samples.isEmpty())
            m_condition.wait(m_lock);
        if (m_aborted)
            return nullptr;
        generation = m_generation;
        return &m_samples.first()->configuration();
    }

    enum class TakeResult { Sample, Stop };
    // Blocks until a sample for this configuration and generation is available.
    // Stop means the decoder should drain and end: the stream ended, the
    // configuration changed, the queue was flushed or the renderer is closing.
    TakeResult take(const HaikuTrackConfiguration* configuration, unsigned generation, RefPtr<MediaSampleHaiku>& sample)
    {
        ThreadSafeWeakPtr<SourceBufferPrivateHaiku> notify;
        TrackID notifyTrackID = 0;
#if ENABLE(ENCRYPTED_MEDIA)
        std::optional<std::array<uint8_t, 16>> key;
#endif
        {
            Locker locker { m_lock };
            while (!m_aborted && m_generation == generation) {
                if (m_samples.isEmpty()) {
                    if (m_endOfStream) break;
                    m_condition.wait(m_lock);
                    continue;
                }
                if (&m_samples.first()->configuration() != configuration) break;
                if (!m_samples.first()->encryption()) break;
#if ENABLE(ENCRYPTED_MEDIA)
                key = m_decryptionContext->key(m_samples.first()->encryption()->keyID);
                if (key) break;
                setWaitingForKey(true);
                // Timed condition waits keep key delivery independent of the
                // decoder, while flush/abort always wake immediately. Samples
                // remain encrypted in the bounded queue until a key arrives.
                m_condition.waitFor(m_lock, 50_ms);
#else
                m_samples.clear();
                break;
#endif
            }
#if ENABLE(ENCRYPTED_MEDIA)
            setWaitingForKey(false);
#endif
            if (m_aborted || m_generation != generation || m_samples.isEmpty())
                return TakeResult::Stop;
            if (&m_samples.first()->configuration() != configuration)
                return TakeResult::Stop;
            sample = m_samples.takeFirst();
            if (m_notifyDash && m_samples.size() <= m_capacity / 2) {
                m_notifyDash = false;
                callOnMainThread([weakPlayer = m_weakPlayer] {
                    if (RefPtr player = weakPlayer.get())
                        player->dashRendererReady();
                });
            }
            if (m_wantsNotification && m_samples.size() <= m_capacity / 2) {
                m_wantsNotification = false;
                notify = WTF::move(m_notify);
                notifyTrackID = m_notifyTrackID;
            }
        }
        if (RefPtr buffer = notify.get())
            buffer->rendererReadyForMoreSamples(notifyTrackID);
#if ENABLE(ENCRYPTED_MEDIA)
        if (sample->encryption()) {
            std::vector<uint8_t> clear;
            bool decrypted = key && SummitMP4::decryptCenc(std::span { sample->bytes(), sample->size() }, *sample->encryption(), *key, clear);
            if (key) OPENSSL_cleanse(key->data(), key->size());
            if (!decrypted) {
                m_decryptionFailed = true;
                m_keyStateChanged();
                return TakeResult::Stop;
            }
            sample = sample->withClearBytes(WTF::move(clear));
        }
#endif
        if (m_aborted || m_generation != generation) return TakeResult::Stop;
        return TakeResult::Sample;
    }

    // Lets a renderer wait without holding a sample, waking on flush or abort.
    void waitFor(Seconds timeout, unsigned generation)
    {
        Locker locker { m_lock };
        if (m_aborted || m_generation != generation)
            return;
        m_condition.waitFor(m_lock, timeout);
    }

    bool endOfStreamAndEmpty()
    {
        Locker locker { m_lock };
        return m_endOfStream && m_samples.isEmpty();
    }

    void dropSamplesFor(const HaikuTrackConfiguration* configuration)
    {
        Locker locker { m_lock };
        while (!m_samples.isEmpty() && &m_samples.first()->configuration() == configuration)
            m_samples.removeFirst();
    }

private:
    const size_t m_capacity;
    WeakPtr<MediaPlayerPrivateHaikuMSE> m_weakPlayer;
#if ENABLE(ENCRYPTED_MEDIA)
    Ref<HaikuCencDecryptionContext> m_decryptionContext;
    Function<void()> m_keyStateChanged;
    std::atomic<bool> m_waitingForKey { false };
    std::atomic<bool> m_decryptionFailed { false };
#endif
    Lock m_lock;
    Condition m_condition;
    Deque<Ref<MediaSampleHaiku>> m_samples WTF_GUARDED_BY_LOCK(m_lock);
    std::atomic<unsigned> m_generation { 0 };
    std::atomic<bool> m_aborted { false };
    bool m_endOfStream WTF_GUARDED_BY_LOCK(m_lock) { false };
    bool m_notifyDash WTF_GUARDED_BY_LOCK(m_lock) { false };
    bool m_wantsNotification WTF_GUARDED_BY_LOCK(m_lock) { false };
    ThreadSafeWeakPtr<SourceBufferPrivateHaiku> m_notify WTF_GUARDED_BY_LOCK(m_lock);
    TrackID m_notifyTrackID WTF_GUARDED_BY_LOCK(m_lock) { 0 };
};

// #pragma mark - Video

class HaikuMSEVideoRenderer {
    WTF_MAKE_NONCOPYABLE(HaikuMSEVideoRenderer);
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(HaikuMSEVideoRenderer);
public:
    HaikuMSEVideoRenderer(MediaPlayerPrivateHaikuMSE& player, const HaikuMSEClock& clock)
        : m_weakPlayer(player)
        , m_clock(clock)
        , m_queue(90, player)
    {
        m_presentationThread = Thread::create("Summit MSE present"_s, [this] { presentFrames(); }, ThreadType::Graphics, Thread::QOS::UserInteractive);
        m_thread = Thread::create("Summit MSE video"_s, [this] { run(); }, ThreadType::Graphics, Thread::QOS::UserInteractive);
    }

    ~HaikuMSEVideoRenderer()
    {
        m_queue.abort();
        {
            Locker locker { m_outputLock };
            m_outputCondition.notifyAll();
        }
        if (m_thread)
            m_thread->waitForCompletion();
        if (m_presentationThread)
            m_presentationThread->waitForCompletion();
    }

    void enqueue(Ref<MediaSampleHaiku>&& sample)
    {
        // A hidden page's video is not decoded: its samples are let go as
        // they come, and the source buffer gives them again on resuming.
        if (m_suspendedHaiku) {
            ++m_samplesSkippedHiddenHaiku;
            return;
        }
        if (!m_enqueuedSinceFlush.exchange(true))
            MSE_TRACE("video first sample enqueued pts=%.3f sync=%d\n", sample->presentationTime().toDouble(), sample->isSync());
        m_queue.enqueue(WTF::move(sample));
    }
    void setSuspendedHaiku(bool suspended)
    {
        if (m_suspendedHaiku == suspended)
            return;
        m_suspendedHaiku = suspended;
        MSE_TRACE("video %s for a hidden page (%u samples skipped)\n", suspended ? "suspended" : "resumed", m_samplesSkippedHiddenHaiku.load());
        if (suspended)
            flush();
    }
    bool isSuspendedHaiku() const { return m_suspendedHaiku; }
    bool isReadyForMore(bool notifyDash = false) { return m_queue.isReadyForMore(notifyDash); }
#if ENABLE(ENCRYPTED_MEDIA)
    bool waitingForKey() const { return m_queue.waitingForKey(); }
    bool decryptionFailed() const { return m_queue.decryptionFailed(); }
#endif
    void requestReadyNotification(ThreadSafeWeakPtr<SourceBufferPrivateHaiku>&& buffer, TrackID trackID) { m_queue.requestReadyNotification(WTF::move(buffer), trackID); }
    void setEndOfStream() { m_queue.setEndOfStream(); }
    void flush()
    {
        // Serialize generation changes with publication, so an old picture
        // cannot satisfy preroll or replace the paused seek target afterward.
        Locker locker { m_outputLock };
        m_hasFrameSinceFlush = false;
        m_enqueuedSinceFlush = false;
        m_queue.flush();
        m_outputFrames.clear();
        m_outputBytes = 0;
        m_outputCondition.notifyAll();
        MSE_TRACE("video flush generation=%u\n", m_queue.generation());
    }
    // The picture at the current position is on screen, so the clock can run.
    bool hasFrameSinceFlush() const { return m_hasFrameSinceFlush; }

#if USE(SKIA)
    sk_sp<SkImage> currentFrame()
    {
        Locker locker { m_frameLock };
#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
        // A picture that went to the compositor as planes becomes an image
        // only when something paints it (a canvas, or the video before it is
        // composited).
        if (!m_frame && m_framePlanes) {
            const auto& layout = m_framePlanesLayout;
            auto pixels = SkData::MakeUninitialized(size_t(layout.width) * 4 * layout.height);
            AddOnVideoDecoderHaiku::convertToBGRA(static_cast<const uint8_t*>(m_framePlanes->data()), layout,
                static_cast<uint8_t*>(pixels->writable_data()), size_t(layout.width) * 4);
            auto info = SkImageInfo::Make(layout.width, layout.height, kBGRA_8888_SkColorType, kOpaque_SkAlphaType, SkColorSpace::MakeSRGB());
            m_frame = SkImages::RasterFromData(info, WTF::move(pixels), size_t(layout.width) * 4);
        }
#endif
        return m_frame;
    }
#endif
#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
    void setLayerBufferProxy(RefPtr<CoordinatedPlatformLayerBufferProxy>&& proxy)
    {
        Locker locker { m_frameLock };
        if (proxy && m_layerBufferProxy)
            proxy->takeOverFromHaiku(*m_layerBufferProxy);
        m_layerBufferProxy = WTF::move(proxy);
    }
#endif
    struct PresentedFrame {
        unsigned count { 0 };
        int64_t pts { 0 };
        IntSize size;
    };

    PresentedFrame lastPresentedFrame()
    {
        Locker locker { m_frameLock };
        return m_lastPresentedFrame;
    }
    // A frame the compositor replaced before it showed it was not presented
    // (getVideoPlaybackQuality() counts it dropped): sites such as YouTube
    // choose a lighter stream when too many are, as they do in browsers
    // whose compositor reports them. SUMMIT_COUNT_UNSHOWN_FRAMES=0 counts
    // every frame handed to the compositor as presented, as before.
    unsigned presentedFrames() { return lastPresentedFrame().count - m_unshownFrames; }
    unsigned droppedFrames() const { return m_droppedFrames + m_unshownFrames; }
    // For the browser's debugging tools (engineDescription()): the decoder
    // the last setup chose and how it went.
    struct DecoderInfo {
        std::string name;
        std::string shortName;
        bool namedAddOn { false };
        status_t status { B_NO_INIT };
        IntSize size;
        unsigned setups { 0 };
        double setupMs { 0 };
        // What the decoder delivers: BGRA, or I420 or NV12 planes.
        const char* pixelFormat { "BGRA" };
    };
    DecoderInfo decoderInfo()
    {
        Locker locker { m_frameLock };
        return m_decoderInfo;
    }
    unsigned unshownFrames() const { return m_unshownFrames; }

private:
    void run()
    {
        while (!m_queue.aborted()) {
            unsigned generation = 0;
            RefPtr configuration = m_queue.waitForSample(generation);
            if (!configuration)
                return;
            if (generation != m_lastGeneration) {
                m_lastGeneration = generation;
                m_queuedSinceFlush = false;
                m_nonDisplaying.clear();
                m_decodedBeforeTarget = 0;
                m_skippedBeforeTarget = 0;
            }
            if (!decodeWith(*configuration, generation)) {
                m_queue.dropSamplesFor(configuration.get());
                if (!m_queue.aborted() && m_queue.generation() == generation) {
                    callOnMainThread([weakPlayer = m_weakPlayer] {
                        if (RefPtr player = weakPlayer.get())
                            player->decodingFailed();
                    });
                }
            }
        }
    }

    // Decodes every sample that has this configuration. Returns false if no
    // decoder can be made for it.
    bool decodeWith(const HaikuTrackConfiguration& configuration, unsigned generation)
    {
        auto& info = configuration.info;
        uint32 codec = isH264(info.codec) ? ffmpegCodecH264 : info.codec == "vp08" ? ffmpegCodecVP8
            : info.codec == "vp09" ? ffmpegCodecVP9 : info.codec == "av01" ? ffmpegCodecAV1
            : info.codec == "hvc1" || info.codec == "hev1" ? ffmpegCodecHEVC : 0;
        if (!codec || !info.width || !info.height) {
            MSE_TRACE("video codec %s %ux%u is not supported\n", info.codec.c_str(), info.width, info.height);
            return false;
        }
        media_format format;
        if (!makeEncodedFormat(codec, true, format))
            return false;
        format.u.encoded_video.output.display.line_width = info.width;
        format.u.encoded_video.output.display.line_count = info.height;
        format.u.encoded_video.output.field_rate = 30;
        format.u.encoded_video.output.pixel_width_aspect = 1;
        format.u.encoded_video.output.pixel_height_aspect = 1;

        // The avcC record's byte 4 gives the NAL length field's size.
        const unsigned nalLengthSize = isH264(info.codec) && info.codecConfig.size() > 4 ? (info.codecConfig[4] & 3) + 1 : 0;
        const std::span<const uint8_t> codecConfig { info.codecConfig.data(), info.codecConfig.size() };
        RefPtr<MediaSampleHaiku> current;
        // The time of the first picture given to the decoder: the random
        // access point it starts at.
        std::optional<int64_t> firstFedTime;
        // The samples a decoder took while it was set up, given again to the
        // next one when it refused the stream.
        Vector<RefPtr<MediaSampleHaiku>> taken;
        size_t replayed = 0;
        bool keepTaken = true;
        // Retain compressed samples from a keyframe until every older output
        // has been consumed. Reordering can leave old pictures pending after
        // the decoder has read the next keyframe, so retain both GOPs then.
        Vector<RefPtr<MediaSampleHaiku>> recoverySamples;
        size_t recoveryBytes = 0;
        const bool tryAddOn = AddOnVideoDecoderHaiku::canDecode(format, codecConfig);
        bool keepRecovery = tryAddOn;
        bool recoveryLimitReached = false;
        std::optional<int64_t> lastHardwareOutput;
        bool replayingHardwareOutput = false;
        // Named hardware decoders return the timestamp of the actual picture.
        // Software timestamp recovery starts below, after addon negotiation.
        bool useInputTimeline = false;
        // Pictures whose decoder timestamp is still to be compared with the
        // container's before the container timeline is dropped (see
        // containerTimestampsModeHaiku()).
        unsigned timelineChecksLeft = 0;
        VideoPresentationTimelineHaiku inputTimeline;
        bool invalidTimeline = false;
        auto nextChunk = [&](const void** data, size_t* size, media_header* header) -> status_t {
            // Cached recovery samples must stop promptly on a seek as well.
            if (m_queue.aborted() || m_queue.generation() != generation)
                return B_CANCELED;
            RefPtr<MediaSampleHaiku> next;
            if (replayed < taken.size())
                next = taken[replayed++];
            else {
                while (true) {
                    if (m_queue.take(&configuration, generation, next) == HaikuMSESampleQueue::TakeResult::Stop) {
                        // After a flush (or when closing) the pictures still in
                        // the decoder are not wanted: it stops at once. At the
                        // end of the stream it gives them out first. The
                        // Raspberry Pi's decoder, told the stream ended, waits
                        // for the firmware to say so too, which after a flush
                        // never came: the video stopped for good.
                        return m_queue.aborted() || m_queue.generation() != generation ? B_CANCELED : B_LAST_BUFFER_ERROR;
                    }
                    // A seek decodes from the keyframe before the target (5 s of
                    // pictures on YouTube, 0.75 s of decoding at 60 frames/s);
                    // the pictures nothing refers to can be left out.
                    if (next->isNonDisplaying() && skipDisposableBeforeTarget()
                        && isDisposableH264({ next->bytes(), next->size() }, nalLengthSize)) {
                        ++m_skippedBeforeTarget;
                        continue;
                    }
                    break;
                }
                if (next->isNonDisplaying()) {
                    m_nonDisplaying.append(toMicroseconds(next->presentationTime()));
                    ++m_decodedBeforeTarget;
                }
                if (keepRecovery) {
                    recoverySamples.append(next);
                    recoveryBytes += next->size();
                    // Switch now, while every consumed packet is still
                    // available. At most one extra demuxed packet is held.
                    if (recoverySamples.size() > 512 || recoveryBytes > 64 * 1024 * 1024)
                        recoveryLimitReached = true;
                }
                if (keepTaken) {
                    if (taken.size() >= 256)
                        return B_MEDIA_BAD_FORMAT;
                    taken.append(next);
                    replayed = taken.size();
                }
            }
            current = WTF::move(next);
            if (keepRecovery && recoveryLimitReached)
                return B_BUFFER_OVERFLOW;
            std::memset(header, 0, sizeof(*header));
            header->type = B_MEDIA_ENCODED_VIDEO;
            header->start_time = toMicroseconds(current->presentationTime());
            if (!firstFedTime)
                firstFedTime = header->start_time;
            if (useInputTimeline && !inputTimeline.append(header->start_time)) {
                invalidTimeline = true;
                return B_MEDIA_BAD_FORMAT;
            }
            header->size_used = current->size();
            if (current->isSync())
                header->u.encoded_video.field_flags = B_MEDIA_KEY_FRAME;
            *data = current->bytes();
            *size = current->size();
            return B_OK;
        };
        bigtime_t setupStarted = system_time();

        // Explicitly selected AMD or Raspberry Pi decoder first, or the
        // Cubie's kept from before a seek of this stream (see below).
        std::unique_ptr<AddOnVideoDecoderHaiku> addOn;
        const KeptDecoderKey key { info.codec, info.width, info.height, info.codecConfig };
        if (auto kept = std::exchange(m_keptAddOn, nullptr)) {
            if (tryAddOn && m_keptAddOnKey == key) {
                kept->setChunkSource([&](const void** data, size_t* size, media_header* header) {
                    return nextChunk(data, size, header);
                });
                if (kept->seekedTo(0, 0) == B_OK) {
                    addOn = WTF::move(kept);
                    MSE_TRACE("video decoder %s kept across the seek\n", addOn->codecInfo().pretty_name);
                }
            }
            // One that does not fit goes before another is made.
        }
        if (tryAddOn && !addOn) {
            addOn = AddOnVideoDecoderHaiku::create(format, codecConfig, [&](const void** data, size_t* size, media_header* header) {
                return nextChunk(data, size, header);
#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
            }, sendPlanesHaiku());
#else
            }, false);
#endif
            if (!addOn) {
                keepRecovery = false;
                recoveryLimitReached = false;
                if (!recoverySamples.isEmpty())
                    taken = WTF::move(recoverySamples);
                replayed = 0;
            }
        }
        // A decoder that stops for a seek (a new generation of this stream)
        // waits for it, where its add-on allows that: the Cubie's video
        // engine needs a new set of physically contiguous pictures for each
        // decoder, which a fragmented memory may no longer have.
        auto keepAcrossSeek = makeScopeExit([&] {
            if (!addOn || !addOn->keptAcrossSeeks() || m_queue.aborted() || m_queue.generation() == generation)
                return;
            // This call's chunks go away with it.
            addOn->setChunkSource([](const void**, size_t* size, media_header*) -> status_t {
                *size = 0;
                return B_CANCELED;
            });
            m_keptAddOnKey = key;
            m_keptAddOn = WTF::move(addOn);
        });
        if (!addOn && (m_queue.aborted() || m_queue.generation() != generation))
            return true;

        // Media Kit's H.264, HEVC and AV1 software decoders reported packet
        // timestamps, including invalid timestamps when draining, before
        // air/OS's ffmpeg add-on passed each chunk's time on as the packet's
        // (jmgasper/haiku@5e72aaf0fe). Their output pictures are ordered;
        // retain input presentation times from the start of software input,
        // including any replayed setup samples, until the decoder has been
        // seen to keep them.
        auto useContainerTimestamps = [&] {
            auto mode = containerTimestampsModeHaiku();
            bool verified = mode == ContainerTimestampsHaiku::UntilVerified && (s_decodersKeepingTimestamps & ffmpegCodecTimestampBit(codec));
            useInputTimeline = mode != ContainerTimestampsHaiku::Never && !verified;
            timelineChecksLeft = useInputTimeline && mode == ContainerTimestampsHaiku::UntilVerified ? timelineChecks : 0;
        };
        if (!addOn && (codec == ffmpegCodecH264 || codec == ffmpegCodecHEVC || codec == ffmpegCodecAV1))
            useContainerTimestamps();

        HaikuChunkDecoder decoder([&](const void** data, size_t* size, media_header* header) {
            return nextChunk(data, size, header);
        });
        status_t status = B_OK;
        media_codec_info codecInfo;
        std::memset(&codecInfo, 0, sizeof(codecInfo));
        int width = 0;
        int height = 0;
        size_t rowBytes = 0;
#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
        // Set when the media kit's decoder (NVDEC) delivers NV12.
        std::optional<AddOnVideoDecoderHaiku::I420Layout> nv12Layout;
#endif
        if (addOn) {
            codecInfo = addOn->codecInfo();
            width = addOn->width();
            height = addOn->height();
            rowBytes = size_t(width) * 4;
        } else {
            status = decoder.SetTo(&format, info.codecConfig.data(), info.codecConfig.size());
            if (status != B_OK) {
                // The add-on the media kit chose failed (the Raspberry Pi 4's image
                // has the ROCK 5's Rockchip decoder first); see MediaDecoderSelectionHaiku.h.
                replayed = 0;
                inputTimeline.clear();
                invalidTimeline = false;
                status = setSoftwareDecoderHaiku(decoder, format, info.codecConfig.data(), info.codecConfig.size());
                std::fprintf(stderr, "Summit media: no decoder add-on took MSE video at first; libavcodec status %ld\n", long(status));
            }
            if (status == B_OK) {
                // NVDEC runs out of pictures on 16 reference frames; see MediaDecoderSelectionHaiku.h.
                media_codec_info chosen = { };
                decoder.GetDecoderInfo(&chosen);
                if (isH264(info.codec) && hardwareDecoderCannotDecodeHaiku(chosen, codecConfig)) {
                    replayed = 0;
                    inputTimeline.clear();
                    invalidTimeline = false;
                    status = setSoftwareDecoderHaiku(decoder, format, info.codecConfig.data(), info.codecConfig.size());
                    std::fprintf(stderr, "Summit media: MSE H.264 with %u reference frames goes to libavcodec instead of %s (status %ld)\n",
                        h264MaxReferenceFrames(codecConfig).value_or(0), chosen.pretty_name, long(status));
                }
            }
            media_format output;
            output.type = B_MEDIA_RAW_VIDEO;
            output.u.raw_video = media_raw_video_format::wildcard;
            output.u.raw_video.display.format = B_RGB32;
            bool half = halfSizeVideoHaiku(info.width, info.height);
            output.u.raw_video.display.line_width = half ? info.width / 2 : info.width;
            output.u.raw_video.display.line_count = half ? info.height / 2 : info.height;
#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
            // NVDEC's pictures as the card wrote them; see MediaDecoderSelectionHaiku.h.
            decoder.GetDecoderInfo(&codecInfo);
            if (status == B_OK && nvdecNV12WantedHaiku(codecInfo)) {
                media_format nv12 = output;
                nv12.u.raw_video.display.format = colorSpaceNV12Haiku;
                if (decoder.SetOutputFormat(&nv12) == B_OK)
                    nv12Layout = nv12LayoutHaiku(nv12);
                if (nv12Layout)
                    output = nv12;
            }
            if (status == B_OK && !nv12Layout)
#else
            if (status == B_OK)
#endif
                status = decoder.SetOutputFormat(&output);
            decoder.GetDecoderInfo(&codecInfo);
#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
            if (status == B_OK && output.u.raw_video.display.format != B_RGB32 && !nv12Layout)
#else
            if (status == B_OK && output.u.raw_video.display.format != B_RGB32)
#endif
                status = B_MEDIA_BAD_FORMAT;
            width = output.u.raw_video.display.line_width;
            height = output.u.raw_video.display.line_count;
            rowBytes = output.u.raw_video.display.bytes_per_row;
            if (!rowBytes)
                rowBytes = size_t(width) * 4;
        }
        keepTaken = false;
        if (!addOn) {
            keepRecovery = false;
            recoverySamples.clear();
        }
        // Unread setup samples must survive a fallback until it consumes them.
        if (replayed == taken.size())
            taken.clear();
        MSE_TRACE("video decoder %s %ux%u status=%ld setup=%.1f ms\n", codecInfo.pretty_name, info.width, info.height,
            long(status), (system_time() - setupStarted) / 1000.0);
        {
            Locker locker { m_frameLock };
            m_decoderInfo.name = codecInfo.pretty_name;
            m_decoderInfo.shortName = codecInfo.short_name;
            m_decoderInfo.namedAddOn = !!addOn;
            m_decoderInfo.status = status;
            m_decoderInfo.size = { width, height };
            m_decoderInfo.setupMs = (system_time() - setupStarted) / 1000.0;
            ++m_decoderInfo.setups;
        }
        // A flush while the decoder was set up (it reads samples to find the
        // picture size) is no reason to drop what the next generation queued.
        if (m_queue.aborted() || m_queue.generation() != generation)
            return true;
        if (status != B_OK || width <= 0 || height <= 0)
            return false;

#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
        // The Raspberry Pi's pictures, and NVDEC's in NV12, go to the
        // compositor as they come, in planes; see
        // CoordinatedPlatformLayerBufferPlanesHaiku.h.
        std::optional<AddOnVideoDecoderHaiku::I420Layout> planes;
        if (nv12Layout)
            planes = nv12Layout;
        else if (addOn && addOn->hasPlanes() && sendPlanesHaiku())
            planes = addOn->layout();
        {
            Locker locker { m_frameLock };
            m_decoderInfo.pixelFormat = planes ? (planes->nv12 ? "NV12" : "I420") : "BGRA";
        }
#endif
        while (!m_queue.aborted() && m_queue.generation() == generation) {
#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
            sk_sp<SkData> pixels = takeBuffer(planes ? (addOn ? addOn->planesSize() : planes->byteSize()) : rowBytes * height);
            void* target = pixels->writable_data();
#elif USE(SKIA)
            sk_sp<SkData> pixels = takeBuffer(rowBytes * height);
            void* target = pixels->writable_data();
#else
            m_scratch.resize(rowBytes * height);
            void* target = m_scratch.mutableSpan().data();
#endif
            media_header header;
            std::memset(&header, 0, sizeof(header));
            media_decode_info decodeInfo { };
            // Pictures before a seek target are decoded only to reach it.
            // The NVDEC add-on skips their pixel conversion when told the
            // first time it will be asked to show.
            if (!m_nonDisplaying.isEmpty())
                decodeInfo.time_to_decode = -(*std::max_element(m_nonDisplaying.begin(), m_nonDisplaying.end()) + 1);
            int64 frames = 0;
#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
            if (planes && addOn)
                status = addOn->decodePlanes(target, &frames, &header, &decodeInfo);
            else
#endif
            status = addOn ? addOn->decode(target, rowBytes, &frames, &header, &decodeInfo)
                : decoder.Decode(target, &frames, &header, &decodeInfo);
            if (status != B_OK) {
                MSE_TRACE("video decoder stopped status=%ld frames=%lld generation=%u invalidTimeline=%d\n", long(status), static_cast<long long>(frames), generation, invalidTimeline);
                if (m_queue.aborted() || m_queue.generation() != generation || status == B_CANCELED)
                    return true;
                if (status == B_INTERRUPTED)
                    continue;
                if (status == B_LAST_BUFFER_ERROR)
                    return !invalidTimeline;
                if (!addOn || invalidTimeline)
                    return false;
                // A decoder can fail before asking for its first packet.
                // Then the queue is untouched and software can start there;
                // there is no keyframe to replay yet. Once input or output
                // has been consumed, recovery still requires a saved GOP.
                if (recoverySamples.isEmpty()) {
                    if (current || lastHardwareOutput)
                        return false;
                } else if (!recoverySamples[0]->isSync())
                    return false;
                std::fprintf(stderr, "Summit media: %s failed (%s); replaying %zu MSE samples in software\n",
                    codecInfo.pretty_name, strerror(status), recoverySamples.size());
                addOn = nullptr;
                keepRecovery = false;
                recoveryLimitReached = false;
                taken = WTF::move(recoverySamples);
                replayed = 0;
                useContainerTimestamps();
                replayingHardwareOutput = true;
                inputTimeline.clear();
                status = setSoftwareDecoderHaiku(decoder, format, info.codecConfig.data(), info.codecConfig.size(), &codecInfo);
                media_format output { };
                output.type = B_MEDIA_RAW_VIDEO;
                output.u.raw_video = media_raw_video_format::wildcard;
                output.u.raw_video.display.format = B_RGB32;
                output.u.raw_video.display.line_width = info.width;
                output.u.raw_video.display.line_count = info.height;
                if (status == B_OK)
                    status = decoder.SetOutputFormat(&output);
                if (m_queue.aborted() || m_queue.generation() != generation)
                    return true;
                const auto& display = output.u.raw_video.display;
                if (status != B_OK || output.type != B_MEDIA_RAW_VIDEO || display.format != B_RGB32
                    || !display.line_width || !display.line_count || display.line_width > 4096 || display.line_count > 4096
                    || display.bytes_per_row < display.line_width * 4 || display.bytes_per_row > 4096 * 4)
                    return false;
                width = display.line_width;
                height = display.line_count;
                rowBytes = display.bytes_per_row;
#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
                planes = std::nullopt;
                {
                    Locker locker { m_frameLock };
                    m_decoderInfo.pixelFormat = "BGRA";
                }
#endif
                continue;
            }
            if (m_queue.generation() != generation)
                break;
            if (!frames)
                continue;
            if (frames != 1)
                return false;
            std::optional<int64_t> presentationTime = useInputTimeline ? inputTimeline.take() : std::optional<int64_t>(header.start_time);
            if (useInputTimeline && timelineChecksLeft) {
                if (presentationTime && *presentationTime == header.start_time) {
                    if (!--timelineChecksLeft) {
                        useInputTimeline = false;
                        inputTimeline.clear();
                        s_decodersKeepingTimestamps |= ffmpegCodecTimestampBit(codec);
                        MSE_TRACE("video decoder %s keeps timestamps: container timeline dropped\n", codecInfo.pretty_name);
                    }
                } else {
                    timelineChecksLeft = 0;
                    MSE_TRACE("video decoder %s gave %lld for %lld: container timeline kept\n", codecInfo.pretty_name,
                        static_cast<long long>(header.start_time), static_cast<long long>(presentationTime.value_or(-1)));
                }
            }
            if (!presentationTime || *presentationTime == INT64_MIN || *presentationTime == INT64_MAX)
                return false;
            int64_t pts = *presentationTime;
            // Replayed pictures rebuild software references, but must not be
            // presented or counted a second time (including late/preroll ones).
            if (replayingHardwareOutput && lastHardwareOutput && pts <= *lastHardwareOutput)
                continue;
            if (addOn) {
                lastHardwareOutput = pts;
                size_t discard = 0;
                int64_t greatestEarlierPTS = INT64_MIN;
                for (size_t i = 0; i < recoverySamples.size(); ++i) {
                    int64_t samplePTS = toMicroseconds(recoverySamples[i]->presentationTime());
                    if (i && recoverySamples[i]->isSync() && samplePTS <= pts && greatestEarlierPTS <= pts)
                        discard = i;
                    greatestEarlierPTS = std::max(greatestEarlierPTS, samplePTS);
                }
                for (size_t i = 0; i < discard; ++i)
                    recoveryBytes -= recoverySamples[i]->size();
                if (discard)
                    recoverySamples.removeAt(0, discard);
            }
            if (replayed == taken.size()) {
                taken.clear();
                replayed = 0;
            }
            if (mseTraceEnabled())
                MSE_TRACE("video output codec=%s generation=%u pts=%lld native=%lld\n", info.codec.c_str(), generation,
                    static_cast<long long>(pts), static_cast<long long>(header.start_time));
            if (takeNonDisplaying(pts))
                continue;
            // NVDEC hands out the leading pictures of the H.265 CRA picture
            // it started at (RASL), decoded from references it never had:
            // after a seek, the picture shown was garbage. A decoder drops
            // them (H.265 8.1.3, NoRaslOutputFlag), as libavcodec does; so
            // does this, for any picture before the one it started at.
            if (addOn && firstFedTime && pts < *firstFedTime && !std::strcmp(addOn->codecInfo().short_name, "nvdec hevc"))
                continue;
            if (!m_queuedSinceFlush && (m_decodedBeforeTarget || m_skippedBeforeTarget))
                MSE_TRACE("seek target reached: %u pictures decoded before it, %u left out\n", m_decodedBeforeTarget, m_skippedBeforeTarget);
            DecodedFrame frame;
            frame.pts = pts;
            frame.generation = generation;
            frame.size = IntSize(width, height);
#if USE(SKIA)
            frame.pixels = WTF::move(pixels);
            frame.rowBytes = rowBytes;
#endif
#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
            frame.planesLayout = planes;
#endif
            if (!enqueueFrame(WTF::move(frame)))
                break;
            m_queuedSinceFlush = true;
        }
        return true;
    }

    struct DecodedFrame {
        int64_t pts { 0 };
        unsigned generation { 0 };
        IntSize size;
#if USE(SKIA)
        sk_sp<SkData> pixels;
        size_t rowBytes { 0 };
#endif
#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
        std::optional<AddOnVideoDecoderHaiku::I420Layout> planesLayout;
#endif
        size_t byteSize() const
        {
#if USE(SKIA)
            return pixels->size();
#else
            return 0;
#endif
        }
    };

    bool enqueueFrame(DecodedFrame&& frame)
    {
        // Let decoding absorb short expensive pictures while presentation
        // follows the clock independently. Bound both count and memory; one
        // frame larger than the byte budget may enter an otherwise empty queue.
        constexpr size_t maxFrames = 6;
        constexpr size_t maxBytes = 64 * 1024 * 1024;
        Locker locker { m_outputLock };
        while (!m_queue.aborted() && m_queue.generation() == frame.generation) {
            if (m_outputFrames.isEmpty() || (m_outputFrames.size() < maxFrames
                && frame.byteSize() <= maxBytes && m_outputBytes <= maxBytes - frame.byteSize())) {
                m_outputBytes += frame.byteSize();
                m_outputFrames.append(WTF::move(frame));
                m_outputCondition.notifyAll();
                return true;
            }
            m_outputCondition.wait(m_outputLock);
        }
        return false;
    }

    void presentFrames()
    {
        unsigned presentationGeneration = UINT_MAX;
        while (!m_queue.aborted()) {
            DecodedFrame frame;
            {
                Locker locker { m_outputLock };
                while (!m_queue.aborted() && m_outputFrames.isEmpty())
                    m_outputCondition.wait(m_outputLock);
                if (m_queue.aborted())
                    return;
                frame = m_outputFrames.takeFirst();
                m_outputBytes -= frame.byteSize();
                m_outputCondition.notifyAll();
            }
            if (presentationGeneration != frame.generation) {
                presentationGeneration = frame.generation;
                m_presentedSinceFlush = false;
            }
            if (!waitUntilDue(frame.pts, frame.generation))
                continue;
            Locker locker { m_outputLock };
            if (m_queue.aborted() || m_queue.generation() != frame.generation)
                continue;
            __int128 lateness = m_clock.isRunning() ? static_cast<__int128>(m_clock.now()) - frame.pts : 0;
            if (m_presentedSinceFlush && lateness > 80000) {
                ++m_droppedFrames;
                continue;
            }
#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
            if (frame.planesLayout) {
                presentPlanes(WTF::move(frame.pixels), *frame.planesLayout);
                didPresent(frame);
                continue;
            }
#endif
#if USE(SKIA)
            auto imageInfo = SkImageInfo::Make(frame.size.width(), frame.size.height(), kBGRA_8888_SkColorType, kOpaque_SkAlphaType, SkColorSpace::MakeSRGB());
            auto image = SkImages::RasterFromData(imageInfo, WTF::move(frame.pixels), frame.rowBytes);
            if (!image)
                continue;
            present(WTF::move(image));
#endif
            didPresent(frame);
        }
    }

    bool takeNonDisplaying(int64_t pts)
    {
        for (size_t i = 0; i < m_nonDisplaying.size(); ++i) {
            if (m_nonDisplaying[i] == pts) {
                m_nonDisplaying.removeAt(i);
                return true;
            }
        }
        return false;
    }

    bool waitUntilDue(int64_t pts, unsigned generation)
    {
        while (!m_queue.aborted() && m_queue.generation() == generation) {
            // The first frame after a flush is the picture at the seek target;
            // show it at once, even while paused.
            if (!m_presentedSinceFlush)
                return true;
            // End-of-stream can stop the clock while the decoder drains its
            // last pictures. Frames already due must still be presented.
            __int128 wait = static_cast<__int128>(pts) - m_clock.now();
            if (wait <= 3000)
                return true;
            auto rate = m_clock.rate();
            if (!m_clock.isRunning() || !rate) {
                m_queue.waitFor(10_ms, generation);
                continue;
            }
            m_queue.waitFor(Seconds::fromMicroseconds(std::min(20000.0, static_cast<double>(wait - 2000) / rate)), generation);
        }
        return false;
    }

#if USE(SKIA)
    sk_sp<SkData> takeBuffer(size_t size)
    {
        // A buffer is free again once no image refers to it.
        for (auto& buffer : m_buffers) {
            if (buffer->unique() && buffer->size() == size)
                return buffer;
        }
        m_buffers.removeAllMatching([](auto& buffer) { return buffer->unique(); });
        auto buffer = SkData::MakeUninitialized(size);
        if (m_buffers.size() < 8)
            m_buffers.append(buffer);
        return buffer;
    }

    void present(sk_sp<SkImage>&& image)
    {
#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
        RefPtr<CoordinatedPlatformLayerBufferProxy> proxy;
#endif
        {
            Locker locker { m_frameLock };
            m_frame = image;
#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
            m_framePlanes = nullptr;
            proxy = m_layerBufferProxy;
#endif
        }
#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
        // Hand the frame to the compositor directly, so a busy page thread
        // does not hold it back and no tile has to be repainted for it.
        if (proxy && proxy->acceptsDisplayBufferHaiku()) {
            if (RefPtr nativeImage = NativeImage::create(WTF::move(image))) {
                noteReplacedUnshown(proxy->setDisplayBufferHaiku([&]() -> std::unique_ptr<CoordinatedPlatformLayerBuffer> {
                    return CoordinatedPlatformLayerBufferNativeImage::create(Ref { *nativeImage }, nullptr);
                }));
            }
        }
#endif
    }

#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
    void presentPlanes(sk_sp<SkData>&& planes, const AddOnVideoDecoderHaiku::I420Layout& layout)
    {
        RefPtr<CoordinatedPlatformLayerBufferProxy> proxy;
        {
            Locker locker { m_frameLock };
            m_frame = nullptr;
            m_framePlanes = planes;
            m_framePlanesLayout = layout;
            proxy = m_layerBufferProxy;
        }
        if (proxy && proxy->acceptsDisplayBufferHaiku()) {
            noteReplacedUnshown(proxy->setDisplayBufferHaiku([&]() -> std::unique_ptr<CoordinatedPlatformLayerBuffer> {
                return makeUnique<CoordinatedPlatformLayerBufferPlanesHaiku>(sk_sp<SkData>(planes), layout);
            }));
        }
    }
#endif

#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
    void noteReplacedUnshown(bool replaced)
    {
        static const bool counts = [] {
            const char* value = std::getenv("SUMMIT_COUNT_UNSHOWN_FRAMES");
            return !value || std::strcmp(value, "0");
        }();
        if (replaced && counts)
            ++m_unshownFrames;
    }
#endif
#endif

    void didPresent(const DecodedFrame& frame)
    {
        {
            Locker locker { m_frameLock };
            m_lastPresentedFrame = { m_lastPresentedFrame.count + 1, frame.pts, frame.size };
        }
        m_presentedSinceFlush = true;
        m_hasFrameSinceFlush = true;
        if (m_repaintQueued.exchange(true))
            return;
        callOnMainThread([weakPlayer = m_weakPlayer, this] {
            RefPtr player = weakPlayer.get();
            if (!player)
                return;
            m_repaintQueued = false;
            player->videoFrameAvailable();
        });
    }

    WeakPtr<MediaPlayerPrivateHaikuMSE> m_weakPlayer;
    const HaikuMSEClock& m_clock;
    HaikuMSESampleQueue m_queue;
    RefPtr<Thread> m_thread;
    RefPtr<Thread> m_presentationThread;
    Lock m_outputLock;
    Condition m_outputCondition;
    Deque<DecodedFrame> m_outputFrames WTF_GUARDED_BY_LOCK(m_outputLock);
    size_t m_outputBytes WTF_GUARDED_BY_LOCK(m_outputLock) { 0 };
    unsigned m_lastGeneration { UINT_MAX };
    // A named add-on's decoder kept across a seek, and the stream it
    // decodes (video thread; see decodeWith()).
    struct KeptDecoderKey {
        std::string codec;
        uint32_t width { 0 };
        uint32_t height { 0 };
        std::vector<uint8_t> codecConfig;
        bool operator==(const KeptDecoderKey&) const = default;
    };
    std::unique_ptr<AddOnVideoDecoderHaiku> m_keptAddOn;
    KeptDecoderKey m_keptAddOnKey;
    bool m_queuedSinceFlush { false }; // Decoder thread only.
    bool m_presentedSinceFlush { false }; // Presentation thread only.
    Vector<int64_t> m_nonDisplaying;
    unsigned m_decodedBeforeTarget { 0 };
    unsigned m_skippedBeforeTarget { 0 };
    std::atomic<bool> m_repaintQueued { false };
    std::atomic<bool> m_hasFrameSinceFlush { false };
    std::atomic<bool> m_enqueuedSinceFlush { false };
    std::atomic<bool> m_suspendedHaiku { false };
    std::atomic<unsigned> m_samplesSkippedHiddenHaiku { 0 };
    std::atomic<unsigned> m_droppedFrames { 0 };
    std::atomic<unsigned> m_unshownFrames { 0 };
    Lock m_frameLock;
#if USE(SKIA)
    Vector<sk_sp<SkData>> m_buffers;
    sk_sp<SkImage> m_frame WTF_GUARDED_BY_LOCK(m_frameLock);
#endif
#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
    // The newest picture when it came as planes; m_frame is made from it on demand.
    sk_sp<SkData> m_framePlanes WTF_GUARDED_BY_LOCK(m_frameLock);
    AddOnVideoDecoderHaiku::I420Layout m_framePlanesLayout WTF_GUARDED_BY_LOCK(m_frameLock);
#endif
#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
    RefPtr<CoordinatedPlatformLayerBufferProxy> m_layerBufferProxy WTF_GUARDED_BY_LOCK(m_frameLock);
#endif
#if USE(SKIA)
#else
    Vector<uint8_t> m_scratch;
#endif
    PresentedFrame m_lastPresentedFrame WTF_GUARDED_BY_LOCK(m_frameLock);
    DecoderInfo m_decoderInfo WTF_GUARDED_BY_LOCK(m_frameLock);
};

// #pragma mark - Audio

class HaikuMSEAudioRenderer {
    WTF_MAKE_NONCOPYABLE(HaikuMSEAudioRenderer);
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(HaikuMSEAudioRenderer);
public:
    HaikuMSEAudioRenderer(MediaPlayerPrivateHaikuMSE& player, const HaikuMSEClock& clock)
        : m_weakPlayer(player)
        , m_clock(clock)
        , m_queue(120, player)
    {
        m_thread = Thread::create("Summit MSE audio decoder"_s, [this] { run(); }, ThreadType::Audio, Thread::QOS::UserInteractive);
    }

    ~HaikuMSEAudioRenderer()
    {
        m_queue.abort();
        {
            Locker locker { m_pcmLock };
            m_pcmCondition.notifyAll();
        }
        if (m_thread)
            m_thread->waitForCompletion();
        releaseOutput();
    }

    void enqueue(Ref<MediaSampleHaiku>&& sample) { m_queue.enqueue(WTF::move(sample)); }
    bool isReadyForMore(bool notifyDash = false) { return m_queue.isReadyForMore(notifyDash); }
#if ENABLE(ENCRYPTED_MEDIA)
    bool waitingForKey() const { return m_queue.waitingForKey(); }
    bool decryptionFailed() const { return m_queue.decryptionFailed(); }
#endif
    void requestReadyNotification(ThreadSafeWeakPtr<SourceBufferPrivateHaiku>&& buffer, TrackID trackID) { m_queue.requestReadyNotification(WTF::move(buffer), trackID); }
    void setEndOfStream() { m_queue.setEndOfStream(); }
    void flush()
    {
        m_queue.flush();
        Locker locker { m_pcmLock };
        m_pcm.clear();
        m_pcmFrames = 0;
        m_lastPCMEnd = m_clock.now();
        m_pcmCondition.notifyAll();
    }

    // Main thread.
    void setPlaying(bool playing)
    {
        m_playing = playing;
        updateOutput();
    }
    void setVolume(float volume)
    {
        m_volume = volume;
        if (m_soundPlayer)
            m_soundPlayer->SetVolume(m_muted ? 0 : volume);
    }
    void setMuted(bool muted)
    {
        m_muted = muted;
        updateOutput();
    }
    void playbackRateChanged()
    {
        // The mixer resamples PCM at the input rate negotiated by BSoundPlayer.
        releaseOutput();
    }
    // Main thread, from the player's timer: the output needs the decoded
    // format, which is only known after the first chunk.
    void updateOutput()
    {
        auto rate = m_clock.rate();
        bool wanted = m_playing && !m_muted && m_formatKnown && rate >= 0.25 && rate <= 4;
        if (!wanted) {
            if (m_soundPlayer && m_outputStarted) {
                m_soundPlayer->Stop(false);
                m_outputStarted = false;
            }
            if (m_muted)
                releaseOutput();
            return;
        }
        if (!m_soundPlayer) {
            media_raw_audio_format format;
            {
                Locker locker { m_pcmLock };
                format = m_format;
                format.frame_rate *= rate;
            }
            BMediaRoster* roster = BMediaRoster::Roster();
            media_node output;
            if (!roster || roster->GetAudioOutput(&output) != B_OK)
                return;
            roster->ReleaseNode(output);
            m_soundPlayer = new BSoundPlayer(&format, "Summit MSE audio", playCallback, nullptr, this);
            if (m_soundPlayer->InitCheck() != B_OK) {
                MSE_TRACE("audio output failed: %ld\n", long(m_soundPlayer->InitCheck()));
                delete m_soundPlayer;
                m_soundPlayer = nullptr;
                return;
            }
            m_latency = m_soundPlayer->Latency();
            m_soundPlayer->SetVolume(m_volume);
            m_soundPlayer->SetHasData(true);
            MSE_TRACE("audio output %.0f Hz %lu channels latency=%.1f ms\n", format.frame_rate, (unsigned long)format.channel_count, m_latency / 1000.0);
        }
        if (!m_outputStarted) {
            m_soundPlayer->Start();
            m_outputStarted = true;
        }
    }

    // Main thread: the output's state for the browser's debugging tools
    // (engineDescription()).
    Ref<JSON::Object> diagnostics()
    {
        auto object = JSON::Object::create();
        object->setBoolean("output"_s, !!m_soundPlayer);
        object->setBoolean("outputStarted"_s, m_outputStarted);
        object->setBoolean("playing"_s, m_playing);
        object->setBoolean("muted"_s, m_muted);
        object->setDouble("volume"_s, m_volume);
        object->setBoolean("formatKnown"_s, m_formatKnown);
        object->setDouble("latencyMs"_s, m_latency / 1000.0);
        {
            Locker locker { m_pcmLock };
            object->setDouble("sampleRate"_s, m_format.frame_rate);
            object->setInteger("channels"_s, m_format.channel_count);
            object->setDouble("queuedMs"_s, m_format.frame_rate > 0 ? m_pcmFrames * 1000.0 / m_format.frame_rate : 0);
            object->setBoolean("outputFormatReady"_s, m_outputFormatReady);
            if (!m_pcm.isEmpty())
                object->setDouble("queuedStart"_s, m_pcm.first().pts / 1000000.0);
        }
        object->setDouble("clock"_s, m_clock.now() / 1000000.0);
        object->setInteger("fills"_s, m_fills.load());
        object->setInteger("playedFrames"_s, m_playedFrames.load());
        return object;
    }

    void outputFormatChanged()
    {
        if (m_formatChanged.exchange(false))
            releaseOutput();
        updateOutput();
        Locker locker { m_pcmLock };
        m_outputFormatReady = true;
        m_pcmCondition.notifyAll();
    }

private:
    struct PCMBlock {
        int64_t pts { 0 };
        Vector<uint8_t> bytes;
        size_t offset { 0 };
    };

    void releaseOutput()
    {
        if (!m_soundPlayer)
            return;
        auto* soundPlayer = std::exchange(m_soundPlayer, nullptr);
        m_outputStarted = false;
        soundPlayer->Stop(true);
        delete soundPlayer;
    }

    void run()
    {
        while (!m_queue.aborted()) {
            unsigned generation = 0;
            RefPtr configuration = m_queue.waitForSample(generation);
            if (!configuration)
                return;
            if (!decodeWith(*configuration, generation)) {
                m_queue.dropSamplesFor(configuration.get());
                if (!m_queue.aborted() && m_queue.generation() == generation) {
                    callOnMainThread([weakPlayer = m_weakPlayer] {
                        if (RefPtr player = weakPlayer.get())
                            player->decodingFailed();
                    });
                }
            }
        }
    }

    bool decodeWith(const HaikuTrackConfiguration& configuration, unsigned generation)
    {
        auto& info = configuration.info;
        uint32 codec = isAAC(info) ? ffmpegCodecAAC : info.codec == "Opus" ? ffmpegCodecOpus
            : info.codec == "vorb" ? ffmpegCodecVorbis : info.codec == "mp1" ? ffmpegCodecMP1
            : info.codec == "mp2" ? ffmpegCodecMP2 : info.codec == "mp3" ? ffmpegCodecMP3
            : info.codec == "ac-3" ? ffmpegCodecAC3 : info.codec == "ec-3" ? ffmpegCodecEAC3 : 0;
        bool packetTimedAudio = info.packetTimedAudio;
        if (!codec || !info.sampleRate || !info.channels) {
            MSE_TRACE("audio codec %s (0x%x) is not supported\n", info.codec.c_str(), info.objectTypeIndication);
            return false;
        }
        media_format format;
        if (!makeEncodedFormat(codec, false, format))
            return false;
        format.u.encoded_audio.output.frame_rate = info.sampleRate;
        format.u.encoded_audio.output.channel_count = info.channels;
        format.u.encoded_audio.output.byte_order = B_MEDIA_HOST_ENDIAN;
        format.u.encoded_audio.frame_size = isAAC(info) ? 1024 : 0;

        // Media Kit's FFmpeg decoder consumes Opus pre-skip without moving
        // the first output timestamp. Decode the entire packet and apply the
        // parser/append-window trims ourselves on the exact PCM timeline.
        auto codecConfig = info.codecConfig;
        if (info.codec == "Opus") {
            if (codecConfig.size() < 19 || std::memcmp(codecConfig.data(), "OpusHead", 8))
                return false;
            codecConfig[10] = codecConfig[11] = 0;
        }
        struct PacketTiming {
            MediaTime presentationTime;
            MediaTime duration;
            MediaTime trimStart;
            MediaTime trimEnd;
            bool nonDisplaying;
            uint64_t consumedFrames { 0 };
        };
        Deque<PacketTiming> packetTimings;
        bool firstPacket = true;
        RefPtr<MediaSampleHaiku> current;
        size_t prerollIndex = 0;
        bool deliveredCurrent = true;
        MediaTime prerollRemaining = MediaTime::zeroTime();
        HaikuChunkDecoder decoder([&](const void** data, size_t* size, media_header* header) -> status_t {
            if (deliveredCurrent) {
                RefPtr<MediaSampleHaiku> next;
                if (m_queue.take(&configuration, generation, next) == HaikuMSESampleQueue::TakeResult::Stop)
                    return B_LAST_BUFFER_ERROR;
                current = WTF::move(next);
                deliveredCurrent = false;
                prerollIndex = 0;
                prerollRemaining = MediaTime::zeroTime();
                for (auto& packet : current->preroll())
                    prerollRemaining += MediaTime(packet.duration, info.timescale);
            }
            PacketTiming timing { current->codedPresentationTime(), current->codedDuration(), current->trimStart(), current->trimEnd(), current->isNonDisplaying() };
            if (prerollIndex < current->preroll().size()) {
                auto& packet = current->preroll()[prerollIndex++];
                timing.presentationTime -= prerollRemaining;
                timing.duration = MediaTime(packet.duration, info.timescale);
                timing.trimStart = timing.trimEnd = MediaTime::zeroTime();
                timing.nonDisplaying = true;
                prerollRemaining -= timing.duration;
                *data = packet.data.data();
                *size = packet.data.size();
            } else {
                deliveredCurrent = true;
                *data = current->bytes();
                *size = current->size();
            }
            // Vorbis' first packet primes the overlapping transform and
            // produces no PCM. Its nominal container duration must not be
            // assigned to the first decoded block from the following packet.
            if (packetTimedAudio && !(firstPacket && info.codec == "vorb")) {
                if (packetTimings.size() >= 512)
                    return B_MEDIA_BAD_FORMAT;
                packetTimings.append(timing);
            }
            firstPacket = false;
            std::memset(header, 0, sizeof(*header));
            header->type = B_MEDIA_ENCODED_AUDIO;
            header->start_time = toMicroseconds(packetTimedAudio ? timing.presentationTime : current->presentationTime());
            header->size_used = *size;
            return B_OK;
        });
        status_t status = decoder.SetTo(&format, codecConfig.data(), codecConfig.size());
        if (status != B_OK)
            status = setSoftwareDecoderHaiku(decoder, format, codecConfig.data(), codecConfig.size());
        media_format output;
        output.type = B_MEDIA_RAW_AUDIO;
        output.u.raw_audio = media_raw_audio_format::wildcard;
        if (status == B_OK)
            status = decoder.SetOutputFormat(&output);
        MSE_TRACE("audio decoder %u Hz %u channels status=%ld format=0x%lx buffer=%lu\n", info.sampleRate, info.channels, long(status),
            (unsigned long)output.u.raw_audio.format, (unsigned long)output.u.raw_audio.buffer_size);
        if (status != B_OK || !output.u.raw_audio.buffer_size || !output.u.raw_audio.channel_count)
            return false;

        size_t sampleSize = output.u.raw_audio.format & media_raw_audio_format::B_AUDIO_SIZE_MASK;
        size_t frameSize = sampleSize * output.u.raw_audio.channel_count;
        if (!frameSize)
            return false;
        {
            Locker locker { m_pcmLock };
            bool changed = m_formatKnown && (m_format.frame_rate != output.u.raw_audio.frame_rate
                || m_format.channel_count != output.u.raw_audio.channel_count || m_format.format != output.u.raw_audio.format);
            // Existing PCM still belongs to the old SoundPlayer format. Let
            // it drain before changing channels, sample width, or sample rate.
            while (changed && (!m_pcm.isEmpty() || m_clock.now() < m_lastPCMEnd) && !m_queue.aborted() && m_queue.generation() == generation)
                m_pcmCondition.waitFor(m_pcmLock, 20_ms);
            if (m_queue.aborted() || m_queue.generation() != generation)
                return true;
            m_format = output.u.raw_audio;
            m_frameSize = frameSize;
            if (changed)
                m_formatChanged = true;
        }
        if (!m_formatKnown.exchange(true) || m_formatChanged) {
            {
                Locker locker { m_pcmLock };
                m_outputFormatReady = false;
            }
            // Reloading can replace the renderer while this task is queued.
            // The player checks ownership before dereferencing the pointer.
            callOnMainThread([weakPlayer = m_weakPlayer, renderer = this] {
                if (RefPtr player = weakPlayer.get())
                    player->audioOutputFormatChanged(renderer);
            });
            Locker locker { m_pcmLock };
            while (!m_outputFormatReady && !m_queue.aborted() && m_queue.generation() == generation)
                m_pcmCondition.waitFor(m_pcmLock, 20_ms);
            if (m_queue.aborted() || m_queue.generation() != generation)
                return true;
        }

        uint64_t decodedPCMFrames = 0;
        uint64_t queuedPCMFrames = 0;
        bool loggedFirstPCM = false;
        auto enqueuePCM = [&](PCMBlock&& block) {
            Locker locker { m_pcmLock };
            if (m_queue.generation() != generation)
                return;
            if (!loggedFirstPCM) {
                MSE_TRACE("audio first PCM codec=%s generation=%u pts=%.6f frames=%zu\n", info.codec.c_str(), generation, block.pts / 1000000.0, block.bytes.size() / frameSize);
                loggedFirstPCM = true;
            }
            queuedPCMFrames += block.bytes.size() / frameSize;
            m_lastPCMEnd = blockEnd(block);
            m_pcmFrames += block.bytes.size() / frameSize;
            m_pcm.append(WTF::move(block));
            // Hold about half a second; drop what the clock has already passed.
            while (!m_queue.aborted() && m_queue.generation() == generation && m_pcmFrames > m_format.frame_rate / 2) {
                if (!m_pcm.isEmpty() && m_clock.isRunning() && blockEnd(m_pcm.first()) < m_clock.now() - 200000) {
                    m_pcmFrames -= (m_pcm.first().bytes.size() - m_pcm.first().offset) / m_frameSize;
                    m_pcm.removeFirst();
                    continue;
                }
                m_pcmCondition.waitFor(m_pcmLock, 20_ms);
            }
        };
        auto pcmFramesFor = [&](const MediaTime& duration) -> uint64_t {
            return std::max<int64_t>(0, std::llround(duration.toDouble() * output.u.raw_audio.frame_rate));
        };
        while (!m_queue.aborted() && m_queue.generation() == generation) {
            PCMBlock block;
            block.bytes.grow(output.u.raw_audio.buffer_size);
            media_header header;
            std::memset(&header, 0, sizeof(header));
            int64 frames = 0;
            status = decoder.Decode(block.bytes.mutableSpan().data(), &frames, &header, nullptr);
            if (status != B_OK || frames <= 0)
                break;
            block.bytes.shrink(std::min<size_t>(block.bytes.size(), size_t(frames) * frameSize));
            decodedPCMFrames += block.bytes.size() / frameSize;
            if (!packetTimedAudio) {
                block.pts = header.start_time;
                enqueuePCM(WTF::move(block));
                continue;
            }
            // A Media Kit output buffer may span several encoded packets.
            // Split on packet boundaries before applying presentation trims,
            // so timestamp gaps and discarded tails don't shift later audio.
            size_t offsetFrames = 0;
            size_t decodedFrames = block.bytes.size() / frameSize;
            while (offsetFrames < decodedFrames) {
                if (packetTimings.isEmpty()) {
                    MSE_TRACE("audio output exceeded its coded packet timeline\n");
                    return false;
                }
                auto& timing = packetTimings.first();
                uint64_t codedFrames = pcmFramesFor(timing.duration);
                uint64_t begin = std::min(codedFrames, pcmFramesFor(timing.trimStart));
                uint64_t end = codedFrames - std::min(codedFrames - begin, pcmFramesFor(timing.trimEnd));
                size_t amount = std::min<uint64_t>(decodedFrames - offsetFrames, codedFrames - timing.consumedFrames);
                uint64_t visibleBegin = std::max(begin, timing.consumedFrames);
                uint64_t visibleEnd = std::min(end, timing.consumedFrames + amount);
                if (!timing.nonDisplaying && visibleEnd > visibleBegin) {
                    PCMBlock visible;
                    visible.pts = toMicroseconds(timing.presentationTime)
                        + std::llround(visibleBegin * 1000000.0 / output.u.raw_audio.frame_rate);
                    size_t byteOffset = (offsetFrames + visibleBegin - timing.consumedFrames) * frameSize;
                    visible.bytes.append(block.bytes.span().subspan(byteOffset, (visibleEnd - visibleBegin) * frameSize));
                    enqueuePCM(WTF::move(visible));
                }
                timing.consumedFrames += amount;
                offsetFrames += amount;
                if (timing.consumedFrames == codedFrames)
                    packetTimings.removeFirst();
            }
        }
        MSE_TRACE("audio finished codec=%s generation=%u decoded=%llu queued=%llu status=%ld\n", info.codec.c_str(), generation,
            static_cast<unsigned long long>(decodedPCMFrames), static_cast<unsigned long long>(queuedPCMFrames), long(status));
        return status == B_OK || status == B_LAST_BUFFER_ERROR || status == B_CANCELED
            || m_queue.aborted() || m_queue.generation() != generation;
    }

    int64_t blockEnd(const PCMBlock& block) const WTF_REQUIRES_LOCK(m_pcmLock)
    {
        return block.pts + int64_t(block.bytes.size() / m_frameSize * 1000000.0 / m_format.frame_rate);
    }

    static void playCallback(void* cookie, void* buffer, size_t size, const media_raw_audio_format&)
    {
        static_cast<HaikuMSEAudioRenderer*>(cookie)->fill(static_cast<uint8_t*>(buffer), size);
    }

    void fill(uint8_t* buffer, size_t size)
    {
        ++m_fills;
        size_t written = 0;
        if (m_clock.isRunning()) {
            Locker locker { m_pcmLock };
            if (m_frameSize && m_format.frame_rate > 0) {
                double microsecondsPerFrame = 1000000.0 / m_format.frame_rate;
                // Media time at which the start of this buffer will be heard.
                int64_t target = m_clock.now() + static_cast<int64_t>(m_latency * m_clock.rate());
                while (written < size && !m_pcm.isEmpty()) {
                    auto& block = m_pcm.first();
                    int64_t blockTime = block.pts + int64_t(block.offset / m_frameSize * microsecondsPerFrame);
                    int64_t outputTime = target + int64_t(written / m_frameSize * microsecondsPerFrame);
                    int64_t drift = blockTime - outputTime;
                    if (drift < -60000) {
                        // Behind the clock: skip ahead.
                        size_t skip = std::min(block.bytes.size() - block.offset, size_t(-drift / microsecondsPerFrame) * m_frameSize);
                        skip = std::max(skip, m_frameSize);
                        block.offset = std::min(block.bytes.size(), block.offset + skip);
                        m_pcmFrames -= skip / m_frameSize;
                    } else if (drift > 60000) {
                        // Ahead of the clock: wait with silence.
                        size_t silence = std::min(size - written, size_t(drift / microsecondsPerFrame) * m_frameSize);
                        if (!silence)
                            break;
                        std::memset(buffer + written, 0, silence);
                        written += silence;
                        continue;
                    } else {
                        size_t count = std::min(size - written, block.bytes.size() - block.offset);
                        count -= count % m_frameSize;
                        if (!count)
                            break;
                        std::memcpy(buffer + written, block.bytes.span().data() + block.offset, count);
                        block.offset += count;
                        written += count;
                        m_pcmFrames -= count / m_frameSize;
                        m_playedFrames += count / m_frameSize;
                    }
                    if (block.offset >= block.bytes.size())
                        m_pcm.removeFirst();
                }
                m_pcmCondition.notifyAll();
            }
        }
        if (written < size)
            std::memset(buffer + written, 0, size - written);
    }

    WeakPtr<MediaPlayerPrivateHaikuMSE> m_weakPlayer;
    const HaikuMSEClock& m_clock;
    HaikuMSESampleQueue m_queue;
    RefPtr<Thread> m_thread;
    Lock m_pcmLock;
    Condition m_pcmCondition;
    Deque<PCMBlock> m_pcm WTF_GUARDED_BY_LOCK(m_pcmLock);
    bool m_outputFormatReady WTF_GUARDED_BY_LOCK(m_pcmLock) { true };
    int64_t m_lastPCMEnd WTF_GUARDED_BY_LOCK(m_pcmLock) { 0 };
    int64_t m_pcmFrames WTF_GUARDED_BY_LOCK(m_pcmLock) { 0 };
    media_raw_audio_format m_format WTF_GUARDED_BY_LOCK(m_pcmLock) { };
    size_t m_frameSize { 0 };
    std::atomic<bool> m_formatKnown { false };
    std::atomic<bool> m_formatChanged { false };
    std::atomic<int64_t> m_latency { 0 };
    std::atomic<unsigned> m_fills { 0 };
    std::atomic<uint64_t> m_playedFrames { 0 };
    BSoundPlayer* m_soundPlayer { nullptr };
    bool m_outputStarted { false };
    bool m_playing { false };
    bool m_muted { false };
    float m_volume { 1 };
};

// #pragma mark - Engine registration

class MediaPlayerFactoryHaikuMSE final : public MediaPlayerFactory {
private:
    MediaPlayerEnums::MediaEngineIdentifier identifier() const final { return MediaPlayerEnums::MediaEngineIdentifier::HaikuMSE; }
    Ref<MediaPlayerPrivateInterface> createMediaEnginePlayer(MediaPlayer& player) const final { return adoptRef(*new MediaPlayerPrivateHaikuMSE(player)); }
    void getSupportedTypes(HashSet<String>& types) const final { MediaPlayerPrivateHaikuMSE::getSupportedTypes(types); }
    MediaPlayer::SupportsType supportsTypeAndCodecs(const MediaEngineSupportParameters& parameters) const final { return MediaPlayerPrivateHaikuMSE::supportsType(parameters); }
};

void MediaPlayerPrivateHaikuMSE::registerMediaEngine(MediaEngineRegistrar registrar)
{
    if (const char* value = std::getenv("SUMMIT_DISABLE_MSE"); value && value[0] == '1' && !value[1])
        return;
    registrar(makeUnique<MediaPlayerFactoryHaikuMSE>());
}

static const HashSet<String>& mseTypes()
{
    static NeverDestroyed types = [] {
        HashSet<String> result { "video/mp4"_s, "audio/mp4"_s, "audio/aac"_s, "audio/mpeg"_s
#if USE(LIBWEBRTC)
            , "video/webm"_s, "audio/webm"_s
#endif
        };
        if (SummitMPEGTS::Parser::available())
            result.add("video/mp2t"_s);
        return result;
    }();
    return types;
}

// HLS playlists given to an element (a plain src or a typed <source>) play
// through the DASH player's segment machinery: live reloads, AES-128,
// discontinuities, MPEG-TS and fragmented MP4 segments. Before 30 October the
// file player downloaded finite byte-range CMAF playlists only;
// SUMMIT_HLS_FILE_PLAYER=1 gives HLS back to it.
bool nativeHLSInMSEPlayerHaiku()
{
    static const bool enabled = [] {
        const char* value = getenv("SUMMIT_HLS_FILE_PLAYER");
        return !value || !*value || !std::strcmp(value, "0");
    }();
    return enabled;
}

static bool isHLSType(const String& container)
{
    return container == "application/vnd.apple.mpegurl"_s || container == "application/x-mpegurl"_s
        || container == "application/mpegurl"_s || container == "audio/mpegurl"_s || container == "audio/x-mpegurl"_s;
}

void MediaPlayerPrivateHaikuMSE::getSupportedTypes(HashSet<String>& types)
{
    types = mseTypes();
    types.add("application/dash+xml"_s);
    if (nativeHLSInMSEPlayerHaiku()) {
        types.add("application/vnd.apple.mpegurl"_s);
        types.add("application/x-mpegurl"_s);
    }
}

// The ARM boards decode H.264 with their own decoder (rpi_mmal on the
// Raspberry Pi 4, sunxi_cedar on the Radxa Cubie A7S) or, where there is
// none, in software for a fraction of what VP9 and AV1 cost, which they
// only ever decode in software. Offered all three, YouTube took VP9 on the
// Cubie A7S and stayed at 480p, 30 frames a second, for 1.1 cores; offered
// H.264 alone, it played 720p at 60 for 0.9. So there VP9 and AV1 (and
// VP8, WebM's other video codec) are declined to Media Source Extensions
// (and media capabilities, which ask supportsType()), and sites pick H.264.
// SUMMIT_MEDIA_PREFER_H264=0 offers them again, =1 declines them elsewhere.
// Where VP9 has a decoder of its own (the Cubie A7S's video engine since
// air/OS 8bf4a07850) VP9 is offered: 1440p and 2160p come only as VP9 or AV1.
static bool declinesSoftwareOnlyVideoCodecsHaiku()
{
    static const bool declines = [] {
        if (const char* value = getenv("SUMMIT_MEDIA_PREFER_H264"))
            return !std::strcmp(value, "1");
#if CPU(ARM64)
        return true;
#else
        return false;
#endif
    }();
    return declines;
}

static bool declinesVideoCodecHaiku(StringView codec)
{
    if (!declinesSoftwareOnlyVideoCodecsHaiku())
        return false;
    if (codec.startsWith("vp09"_s) || codec.startsWith("vp9"_s))
        return !hardwareVP9DecoderHaiku();
    return true;
}

static bool isSupportedCodec(StringView codec, bool audioOnly)
{
    // H.264 in 8-bit 4:2:0 is what the NVDEC add-on decodes; High 10, 4:2:2
    // and 4:4:4 profiles (0x6e, 0x7a, 0xf4) are refused.
    if (!audioOnly && (codec.startsWith("avc1"_s) || codec.startsWith("avc3"_s))) {
        if (codec.length() >= 7) {
            auto profile = codec.substring(5, 2);
            if (equalLettersIgnoringASCIICase(profile, "6e"_s) || equalLettersIgnoringASCIICase(profile, "7a"_s) || equalLettersIgnoringASCIICase(profile, "f4"_s))
                return false;
        }
        return true;
    }
    return codec == "mp4a.40.2"_s || codec == "mp4a.40.5"_s || codec == "mp4a.40.29"_s || codec == "mp4a.40"_s || codec == "mp4a.67"_s;
}

static bool isSupportedMP4Codec(StringView codec, bool audioOnly)
{
    if (isSupportedCodec(codec, audioOnly) || codec == "ac-3"_s || codec == "ec-3"_s)
        return true;
    if (audioOnly)
        return false;
    if ((codec.startsWith("vp09"_s) || codec.startsWith("av01"_s)) && declinesVideoCodecHaiku(codec))
        return false;
    if (codec.startsWith("vp09"_s)) {
        if (auto vp = parseVPCodecParameters(codec))
            return vp->profile < 2 ? vp->bitDepth == 8 : vp->bitDepth > 8;
    }
    if (auto av1 = parseAV1CodecParameters(codec))
        return validateAV1ConfigurationRecord(*av1);
    if (auto hevc = parseHEVCCodecParameters(codec))
        return !hevc->generalProfileSpace && hevc->generalProfileIDC >= 1 && hevc->generalProfileIDC <= 3;
    return false;
}

// Video types that ask for more frames a second than this are declined
// (YouTube asks with a "framerate" parameter), so sites pick their lower-rate
// streams. The Radxa Cubie A7S (its video engine, sunxi_ve) has no fan and
// throttles within a minute: offered 720p60, YouTube played it at 18-25
// frames a second and went down to 480p30 by itself; capped, it kept 720p30
// at 26-30. SUMMIT_MEDIA_MAX_FRAMERATE=N sets the cap, 0 for none.
static double maxVideoFrameRateHaiku()
{
    static const double rate = [] {
        if (const char* value = getenv("SUMMIT_MEDIA_MAX_FRAMERATE"))
            return std::atof(value);
        return access("/dev/misc/sunxi_ve", F_OK) ? 0.0 : 30.0;
    }();
    return rate;
}

MediaPlayer::SupportsType MediaPlayerPrivateHaikuMSE::supportsType(const MediaEngineSupportParameters& parameters)
{
    MSE_TRACE("supportsType %s\n", makeUTF8CString(parameters.type.raw()).data());
    auto container = parameters.type.containerType().convertToASCIILowercase();
    if (double maxRate = maxVideoFrameRateHaiku(); maxRate > 0 && container.startsWith("video/"_s)) {
        auto frameRate = parameters.type.parameter("framerate"_s);
        if (!frameRate.isNull() && frameRate.toDouble() > maxRate)
            return MediaPlayer::SupportsType::IsNotSupported;
    }
    if (parameters.platformType == PlatformMediaDecodingType::FileOrHLS && (container == "application/dash+xml"_s
        || (isHLSType(container) && nativeHLSInMSEPlayerHaiku()))) {
        for (auto& codec : parameters.type.codecs()) if (!isSupportedCodec(codec, false))
            return MediaPlayer::SupportsType::IsNotSupported;
        return parameters.type.codecs().isEmpty() ? MediaPlayer::SupportsType::MayBeSupported : MediaPlayer::SupportsType::IsSupported;
    }
    if (parameters.platformType != PlatformMediaDecodingType::MediaSource)
        return MediaPlayer::SupportsType::IsNotSupported;
    // Loading a MediaSource asks with no type at all (the URL is a blob:).
    if (container.isEmpty())
        return MediaPlayer::SupportsType::MayBeSupported;
    if (!mseTypes().contains(container))
        return MediaPlayer::SupportsType::IsNotSupported;
    auto codecs = parameters.type.codecs();
    // These byte-stream registrations identify the codec in their MIME
    // type and explicitly prohibit a codecs parameter.
    if (container == "audio/aac"_s || container == "audio/mpeg"_s)
        return parameters.type.parameter(ContentType::codecsParameter()).isNull() ? MediaPlayer::SupportsType::IsSupported : MediaPlayer::SupportsType::IsNotSupported;
    if (codecs.isEmpty())
        return MediaPlayer::SupportsType::MayBeSupported;
    bool audioOnly = container.startsWith("audio/"_s);
    if (container == "video/mp2t"_s) {
        for (auto& codec : codecs) {
            bool supported = codec == "mp4a.40.2"_s || codec == "mp4a.67"_s
                || equalLettersIgnoringASCIICase(codec, "mp4a.69"_s) || equalLettersIgnoringASCIICase(codec, "mp4a.6b"_s)
                || codec == "mp3"_s || codec == "ac-3"_s || codec == "ec-3"_s;
            if (codec.length() == 11 && (codec.startsWith("avc1."_s) || codec.startsWith("avc3."_s))) {
                auto avcString = makeString("avc1."_s, codec.substring(5));
                if (auto avc = parseAVCCodecParameters(avcString))
                    supported = avc->profileIDC == 66 || avc->profileIDC == 77 || avc->profileIDC == 88 || avc->profileIDC == 100;
            } else if (auto hevc = parseHEVCCodecParameters(codec))
                supported = !hevc->generalProfileSpace && hevc->generalProfileIDC >= 1 && hevc->generalProfileIDC <= 3;
            if (!supported)
                return MediaPlayer::SupportsType::IsNotSupported;
        }
        return MediaPlayer::SupportsType::IsSupported;
    }
#if USE(LIBWEBRTC)
    if (container == "video/webm"_s || container == "audio/webm"_s) {
        for (auto& codec : codecs) {
            bool audio = codec == "opus"_s || (codec == "vorbis"_s && SummitWebM::Parser::supportsVorbis());
            bool video = false;
            if (!audioOnly && !declinesVideoCodecHaiku(codec)) {
                if (auto vp = parseVPCodecParameters(codec)) {
                    bool vp8 = vp->codecName == "vp8"_s || vp->codecName == "vp08"_s;
                    video = vp8 ? vp->bitDepth == 8 : (vp->profile < 2 ? vp->bitDepth == 8 : vp->bitDepth > 8);
                } else if (auto av1 = parseAV1CodecParameters(codec))
                    video = validateAV1ConfigurationRecord(*av1);
            }
            if (!audio && !video)
                return MediaPlayer::SupportsType::IsNotSupported;
        }
        return MediaPlayer::SupportsType::IsSupported;
    }
#endif
    for (auto& codec : codecs) {
        if (!isSupportedMP4Codec(codec, audioOnly))
            return MediaPlayer::SupportsType::IsNotSupported;
    }
    return MediaPlayer::SupportsType::IsSupported;
}

// #pragma mark - Player

MediaPlayerPrivateHaikuMSE::MediaPlayerPrivateHaikuMSE(MediaPlayer& player)
    :
#if ENABLE(ENCRYPTED_MEDIA)
    m_decryptionContext(HaikuCencDecryptionContext::create()),
#endif
    m_player(player)
    , m_playbackTimer(RunLoop::mainSingleton(), "MediaPlayerPrivateHaikuMSE::PlaybackTimer"_s, this, &MediaPlayerPrivateHaikuMSE::playbackTimerFired)
    , m_hiddenVideoTimerHaiku(RunLoop::mainSingleton(), "MediaPlayerPrivateHaikuMSE::HiddenVideoTimer"_s, this, &MediaPlayerPrivateHaikuMSE::hiddenVideoTimerFiredHaiku)
{
}

MediaPlayerPrivateHaikuMSE::~MediaPlayerPrivateHaikuMSE()
{
    m_playbackTimer.stop();
    m_dash = nullptr;
    m_dashLoader = nullptr;
    m_videoRenderer = nullptr;
    m_audioRenderer = nullptr;
}

#if !RELEASE_LOG_DISABLED
uint64_t MediaPlayerPrivateHaikuMSE::mediaPlayerLogIdentifier()
{
    return m_player.get()->mediaPlayerLogIdentifier();
}

const Logger& MediaPlayerPrivateHaikuMSE::mediaPlayerLogger()
{
    return m_player.get()->mediaPlayerLogger();
}
#endif

std::optional<bool> MediaPlayerPrivateHaikuMSE::isCrossOrigin(const SecurityOrigin& origin) const
{
    if (m_dashLoader)
        return m_dashLoader->isCrossOrigin(origin);
    return std::nullopt;
}

#if ENABLE(ENCRYPTED_MEDIA)
void MediaPlayerPrivateHaikuMSE::cdmInstanceAttached(CDMInstance& instance)
{
    if (instance.implementationType() != CDMInstance::ImplementationType::ClearKey) return;
    m_cdmInstance = &instance;
    auto& clearKey = downcast<CDMInstanceClearKey>(instance);
    m_decryptionContext->setProxy(static_cast<CDMProxyHaiku*>(clearKey.proxy().get()));
}

void MediaPlayerPrivateHaikuMSE::cdmInstanceDetached(CDMInstance& instance)
{
    if (m_cdmInstance.get() != &instance) return;
    m_decryptionContext->setProxy(nullptr);
    m_cdmInstance = nullptr;
}

void MediaPlayerPrivateHaikuMSE::attemptToDecryptWithInstance(CDMInstance& instance)
{
    if (m_cdmInstance.get() == &instance) cdmInstanceAttached(instance);
}

void MediaPlayerPrivateHaikuMSE::initializationDataEncountered(std::vector<uint8_t>&& headers, ASCIILiteral initDataType)
{
    if (headers.empty()) return;
    if (RefPtr player = m_player.get()) {
        if (m_dashLoader && m_dashLoader->hasInsecureResource())
            player->initializationDataEncountered(emptyString(), nullptr);
        else
            player->initializationDataEncountered(initDataType, ArrayBuffer::create(std::span { headers }));
    }
}

void MediaPlayerPrivateHaikuMSE::encryptionStateChanged()
{
    bool waiting = (m_videoRenderer && m_videoRenderer->waitingForKey()) || (m_audioRenderer && m_audioRenderer->waitingForKey());
    if (std::exchange(m_waitingForKey, waiting) != waiting) {
        if (RefPtr player = m_player.get()) player->waitingForKeyChanged();
    }
    if ((m_videoRenderer && m_videoRenderer->decryptionFailed()) || (m_audioRenderer && m_audioRenderer->decryptionFailed())) {
        m_clock.stop();
        setNetworkState(MediaPlayer::NetworkState::DecodeError);
    }
    updatePlaybackState();
}
#endif

HaikuMSEVideoRenderer& MediaPlayerPrivateHaikuMSE::videoRenderer()
{
    if (!m_videoRenderer)
        m_videoRenderer = makeUnique<HaikuMSEVideoRenderer>(*this, m_clock);
    return *m_videoRenderer;
}

HaikuMSEAudioRenderer& MediaPlayerPrivateHaikuMSE::audioRenderer()
{
    if (!m_audioRenderer) {
        m_audioRenderer = makeUnique<HaikuMSEAudioRenderer>(*this, m_clock);
        m_audioRenderer->setVolume(m_volume);
        m_audioRenderer->setMuted(m_muted);
        m_audioRenderer->setPlaying(m_clock.isRunning());
    }
    return *m_audioRenderer;
}

namespace {
// MPEG-TS (HLS) and WebM (DASH) segments for the DASH player.
class TSSegmentParserHaiku final : public SummitDASH::SegmentParser {
public:
    TSSegmentParserHaiku()
        : m_parser(SummitMPEGTS::Parser::Mode::HLS)
    {
        m_parser.onInitSegment = [this](SummitMP4::InitSegment&& init) { if (onInitSegment) onInitSegment(WTF::move(init)); };
        m_parser.onSample = [this](SummitMP4::Sample&& sample) { if (onSample) onSample(WTF::move(sample)); };
    }
    bool append(const uint8_t* data, size_t size) final { return m_parser.append(data, size); }
    // Each HLS segment is demuxed afresh (keeping the program's committed
    // tables and codec configurations): segments are often cut or encoded
    // separately, and FFmpeg marks packets after a continuity counter jump
    // corrupt. The DASH player maps each segment's clock to the playlist.
    bool endSegment() final
    {
        if (!m_parser.finish())
            return false;
        m_parser.reset();
        return true;
    }
private:
    SummitMPEGTS::Parser m_parser;
};
#if USE(LIBWEBRTC)
class WebMSegmentParserHaiku final : public SummitDASH::SegmentParser {
public:
    WebMSegmentParserHaiku()
    {
        m_parser.onInitSegment = [this](SummitMP4::InitSegment&& init) { if (onInitSegment) onInitSegment(WTF::move(init)); };
        m_parser.onSample = [this](SummitMP4::Sample&& sample) { if (onSample) onSample(WTF::move(sample)); };
    }
    bool append(const uint8_t* data, size_t size) final { return m_parser.append(data, size); }
    bool endSegment() final { m_parser.flushPendingSamples(); return true; }
private:
    SummitWebM::Parser m_parser;
};
#endif
}

void MediaPlayerPrivateHaikuMSE::load(const String& source)
{
    Ref protectedThis { *this };
    cancelLoad();
    m_dash = nullptr;
    m_mediaSourcePrivate = nullptr;
    m_dashConfigurations = { };
    m_dashReadyState = MediaPlayer::ReadyState::HaveNothing;
    m_dashAnnouncedMetadata = false;
    m_dashReportedEnd = 0;
    m_dashSeekableStart = m_dashSeekableEnd = -1;
    m_naturalSize = { };
    m_announcedFirstFrame = false;
    RefPtr player = m_player.get();
    if (!player) return;
    m_dashLoader = DashResourceLoaderHaiku::create(player->mediaResourceLoader(), [weakThis = WeakPtr { *this }](uint64_t identifier, bool success, auto&& data, auto&& url, double elapsed) {
        RefPtr self = weakThis.get();
        if (!self || !self->m_dash) return;
        if (success) self->m_dash->complete(identifier, WTF::move(data), url, elapsed);
        else self->m_dash->failed(identifier);
    });
    SummitDASH::Player::Hooks hooks;
    hooks.request = [this](uint64_t id, const auto& resource, size_t limit) { m_dashLoader->request(id, resource, limit); };
    hooks.cancel = [this](uint64_t id) { if (m_dashLoader) m_dashLoader->cancel(id); };
    hooks.supports = [](const SummitDASH::Representation& representation) {
        if (representation.mimeType.empty()) return false;
#if !ENABLE(ENCRYPTED_MEDIA)
        if (representation.encrypted) return false;
#endif
        // An HLS playlist may leave CODECS out; its segments tell.
        auto type = representation.codecs.empty() ? representation.mimeType : representation.mimeType + "; codecs=\"" + representation.codecs + "\"";
        MediaEngineSupportParameters parameters { .platformType = PlatformMediaDecodingType::MediaSource,
            .type = ContentType { String::fromUTF8(type.c_str()) } };
        return supportsType(parameters) != MediaPlayer::SupportsType::IsNotSupported;
    };
#if ENABLE(ENCRYPTED_MEDIA)
    hooks.protectionSystemHeaders = [this](std::vector<uint8_t>&& headers) { initializationDataEncountered(WTF::move(headers)); };
    hooks.webmKeyID = [this](std::vector<uint8_t>&& keyID) { initializationDataEncountered(WTF::move(keyID), "webm"_s); };
#endif
    hooks.createParser = [](SummitDASH::Container container) -> std::unique_ptr<SummitDASH::SegmentParser> {
        if (container == SummitDASH::Container::MPEG2TS && SummitMPEGTS::Parser::available())
            return std::make_unique<TSSegmentParserHaiku>();
#if USE(LIBWEBRTC)
        if (container == SummitDASH::Container::WebM)
            return std::make_unique<WebMSegmentParserHaiku>();
#endif
        return nullptr;
    };
    hooks.canEnqueue = [this](unsigned track) {
        bool notifyWhenReady = m_paused || !rate();
        return track ? audioRenderer().isReadyForMore(notifyWhenReady) : videoRenderer().isReadyForMore(notifyWhenReady);
    };
    hooks.enqueue = [this](unsigned track, const auto& configuration, auto&& sample, double offset) {
        enqueueDashSample(track, configuration, WTF::move(sample), offset);
    };
    hooks.endTrack = [this](unsigned track) { if (track) audioRenderer().setEndOfStream(); else videoRenderer().setEndOfStream(); };
    hooks.reset = [this](double position) { dashReset(position); };
    hooks.changed = [this] { dashChanged(); };
    hooks.error = [this](const std::string& error, bool network) {
        MSE_TRACE("DASH failed: %s\n", error.c_str());
        m_clock.stop();
        if (m_audioRenderer) m_audioRenderer->setPlaying(false);
        if (auto promise = std::exchange(m_seekPromise, std::nullopt)) promise->reject(network ? PlatformMediaError::NetworkError : PlatformMediaError::ParsingError);
        m_pendingSeek.reset();
        setNetworkState(network ? MediaPlayer::NetworkState::NetworkError : MediaPlayer::NetworkState::FormatError);
        dashChanged();
    };
    m_dash = std::make_unique<SummitDASH::Player>(WTF::move(hooks));
    setNetworkState(MediaPlayer::NetworkState::Loading);
    m_dash->start(makeUTF8CString(source).legacyCStringPointer(), WallTime::now().secondsSinceEpoch().value(), MonotonicTime::now().secondsSinceEpoch().value());
    updatePlaybackState();
}

void MediaPlayerPrivateHaikuMSE::dashReset(double position)
{
    MSE_TRACE("%s reset at %.3f (seekable %.3f-%.3f)\n", m_dash && m_dash->isHLS() ? "HLS" : "DASH", position,
        m_dash ? m_dash->seekableStart() : 0, m_dash ? m_dash->seekableEnd() : 0);
    m_clock.stop();
    m_clock.set(toMicroseconds(MediaTime::createWithDouble(position)));
    m_dashDecodeTarget = position;
    if (m_dash && !m_dash->isLive() && position >= m_dash->duration())
        m_dashDecodeTarget = std::max(0.0, m_dash->duration() - 0.001);
    if (m_videoRenderer) m_videoRenderer->flush();
    if (m_audioRenderer) { m_audioRenderer->setPlaying(false); m_audioRenderer->flush(); }
    m_reachedEnd = false;
    m_prerollStartedAt = { };
}

void MediaPlayerPrivateHaikuMSE::enqueueDashSample(unsigned track, const SummitMP4::TrackInfo& info, SummitMP4::Sample&& sample, double offset)
{
    auto& configuration = m_dashConfigurations[track];
    if (!configuration || !sameDecoding(configuration->info, info)) {
        configuration = HaikuTrackConfiguration::create(info);
        MSE_TRACE("DASH configuration %s %ux%u %u Hz\n", info.codec.c_str(), info.width, info.height, info.sampleRate);
    }
    auto presentation = MediaTime(sample.presentationTime, info.timescale) + MediaTime::createWithDouble(offset);
    auto decode = MediaTime(sample.decodeTime, info.timescale) + MediaTime::createWithDouble(offset);
    auto duration = MediaTime(sample.duration, info.timescale);
    auto flags = sample.isSync ? MediaSample::IsSync : MediaSample::None;
    if (!track && (presentation + duration).toDouble() <= m_dashDecodeTarget) flags = static_cast<MediaSample::SampleFlags>(flags | MediaSample::IsNonDisplaying);
    auto nativeSample = MediaSampleHaiku::create(HaikuSampleData::create(WTF::move(sample.data), WTF::move(sample.encryption)), Ref { *configuration },
        sample.trackID, presentation, decode, duration, flags);
    if (track) audioRenderer().enqueue(WTF::move(nativeSample));
    else videoRenderer().enqueue(WTF::move(nativeSample));
}

void MediaPlayerPrivateHaikuMSE::dashChanged()
{
    if (!m_dash) return;
    Ref protectedThis { *this };
    RefPtr player = m_player.get();
    if (!player) return;
    if (m_dash->hasMetadata() && !m_dashAnnouncedMetadata) {
        m_dashAnnouncedMetadata = true;
        player->characteristicChanged();
    }
    updateDuration(MediaTime::createWithDouble(m_dash->duration()));
    auto ready = MediaPlayer::ReadyState::HaveNothing;
    if (m_dash->hasMetadata() && !m_dash->isStopped()) {
        ready = MediaPlayer::ReadyState::HaveMetadata;
        if (m_dash->hasCurrentData() && (!hasVideo() || (m_videoRenderer && m_videoRenderer->hasFrameSinceFlush()))) {
            auto available = m_dash->bufferedEnd() - currentTime().toDouble();
            ready = m_dash->hasEnded() || available >= 3 ? MediaPlayer::ReadyState::HaveEnoughData
                : available >= 0.1 ? MediaPlayer::ReadyState::HaveFutureData : MediaPlayer::ReadyState::HaveCurrentData;
            if (m_pendingSeek) {
                auto time = m_pendingSeek->time;
                m_pendingSeek.reset();
                if (auto promise = std::exchange(m_seekPromise, std::nullopt)) promise->resolve(time);
            }
        }
    }
    if (m_dashReadyState != ready) { m_dashReadyState = ready; player->readyStateChanged(); }
    if (m_dashReportedEnd != m_dash->bufferedEnd()) { m_dashReportedEnd = m_dash->bufferedEnd(); m_dashLoadingProgress = true; }
    if (m_dashSeekableStart != m_dash->seekableStart() || m_dashSeekableEnd != m_dash->seekableEnd()) {
        m_dashSeekableStart = m_dash->seekableStart(); m_dashSeekableEnd = m_dash->seekableEnd();
        player->seekableTimeRangesChanged();
    }
    if (m_dash->hasEnded()) setNetworkState(MediaPlayer::NetworkState::Loaded);
    updatePlaybackState();
}

void MediaPlayerPrivateHaikuMSE::load(const URL&, const LoadOptions&, MediaSourcePrivateClient& client)
{
    MSE_TRACE("load player=%p\n", this);
    if (m_dash) { cancelLoad(); m_dash = nullptr; m_dashLoader = nullptr; }
    if (RefPtr mediaSourcePrivate = dynamicDowncast<MediaSourcePrivateHaiku>(client.mediaSourcePrivate())) {
        mediaSourcePrivate->setPlayer(this);
        m_mediaSourcePrivate = WTF::move(mediaSourcePrivate);
        client.reOpen();
    } else
        m_mediaSourcePrivate = MediaSourcePrivateHaiku::create(*this, client);
    setNetworkState(MediaPlayer::NetworkState::Loading);
}

void MediaPlayerPrivateHaikuMSE::cancelLoad()
{
    if (m_dash) {
        m_dash->stop();
        if (m_videoRenderer) m_videoRenderer->flush();
        if (m_audioRenderer) m_audioRenderer->flush();
        m_pendingSeek.reset();
        if (auto promise = std::exchange(m_seekPromise, std::nullopt)) promise->reject(PlatformMediaError::Cancelled);
    }
    m_playbackTimer.stop();
    m_clock.stop();
    if (m_audioRenderer)
        m_audioRenderer->setPlaying(false);
}

void MediaPlayerPrivateHaikuMSE::play()
{
    MSE_TRACE("play at %.3f\n", currentTime().toDouble());
    m_paused = false;
    updatePlaybackState();
}

void MediaPlayerPrivateHaikuMSE::pause()
{
    MSE_TRACE("pause at %.3f\n", currentTime().toDouble());
    m_paused = true;
    updatePlaybackState();
}

void MediaPlayerPrivateHaikuMSE::setRateDouble(double requestedRate)
{
    // Both decoders consume forward-ordered samples. A zero rate holds the
    // current position until a forward rate is selected again.
    if (!std::isfinite(requestedRate))
        return;
    auto newRate = std::clamp(requestedRate, 0.0, 16.0);
    if (newRate == rate())
        return;
    if (m_audioRenderer)
        m_audioRenderer->playbackRateChanged();
    m_clock.setRate(newRate);
    updatePlaybackState();
}

FloatSize MediaPlayerPrivateHaikuMSE::naturalSize() const
{
    return m_naturalSize;
}

bool MediaPlayerPrivateHaikuMSE::hasVideo() const
{
    return m_dash ? m_dash->hasVideo() : m_mediaSourcePrivate && m_mediaSourcePrivate->hasVideo();
}

bool MediaPlayerPrivateHaikuMSE::hasAudio() const
{
    return m_dash ? m_dash->hasAudio() : m_mediaSourcePrivate && m_mediaSourcePrivate->hasAudio();
}

MediaTime MediaPlayerPrivateHaikuMSE::currentTime() const
{
    if (m_pendingSeek)
        return m_pendingSeek->time;
    auto time = fromMicroseconds(m_clock.now());
    auto duration = this->duration();
    if (duration.isValid() && !duration.isIndefinite() && time > duration)
        return duration;
    return time;
}

bool MediaPlayerPrivateHaikuMSE::timeIsProgressing() const
{
    return m_clock.isRunning();
}

MediaTime MediaPlayerPrivateHaikuMSE::duration() const
{
    return m_dash ? MediaTime::createWithDouble(m_dash->duration()) : m_mediaSourcePrivate ? m_mediaSourcePrivate->duration() : MediaTime::zeroTime();
}

Ref<MediaTimePromise> MediaPlayerPrivateHaikuMSE::seekToTarget(const SeekTarget& target)
{
    MSE_TRACE("seek to %.3f\n", target.time.toDouble());
    if (auto previous = std::exchange(m_seekPromise, std::nullopt))
        previous->reject(PlatformMediaError::Cancelled);
    m_pendingSeek = target;
    ++m_seekGeneration;
    m_seekPromise.emplace(PlatformMediaError::Cancelled);
    auto promise = m_seekPromise->promise();
    if (m_dash) {
        Ref protectedThis { *this };
        if (!m_dash->hasMetadata() || m_dash->isStopped()) {
            m_pendingSeek.reset(); std::exchange(m_seekPromise, std::nullopt)->reject(PlatformMediaError::NotReady); return promise;
        }
        auto position = std::clamp(target.time.toDouble(), m_dash->seekableStart(), m_dash->seekableEnd());
        m_pendingSeek->time = MediaTime::createWithDouble(position);
        m_dash->seek(position);
        return promise;
    }
    m_reachedEnd = false;
    updatePlaybackState();

    RefPtr mediaSource = m_mediaSourcePrivate;
    if (!mediaSource) {
        std::exchange(m_seekPromise, std::nullopt)->reject(PlatformMediaError::NotReady);
        return promise;
    }
    mediaSource->waitForTarget(target)->whenSettled(RunLoop::currentSingleton(), [weakThis = WeakPtr { *this }](auto&& result) {
        RefPtr protectedThis = weakThis.get();
        if (!protectedThis)
            return;
        if (!result) {
            if (auto seekPromise = std::exchange(protectedThis->m_seekPromise, std::nullopt))
                seekPromise->reject(result.error());
            return;
        }
        auto seekTime = *result;
        RefPtr mediaSource = protectedThis->m_mediaSourcePrivate;
        if (!mediaSource)
            return;
        mediaSource->reenqueueMediaForTime(seekTime)->whenSettled(RunLoop::currentSingleton(), [weakThis, seekTime](auto&& result) {
            RefPtr protectedThis = weakThis.get();
            if (!protectedThis || !result)
                return;
            MSE_TRACE("seek settled at %.3f\n", seekTime.toDouble());
            protectedThis->m_pendingSeek.reset();
            protectedThis->m_clock.set(toMicroseconds(seekTime));
            protectedThis->updatePlaybackState();
            // "seeked" once the picture there is shown, not when its samples
            // are queued: a page that draws the video (a thumbnail, a frame
            // grab) would get the picture from before the seek.
            protectedThis->resolveSeekWhenShown(seekTime, protectedThis->m_seekGeneration, MonotonicTime::now());
        });
    });
    return promise;
}

// A playing video whose page is hidden (another tab, a minimized window) was
// decoded frame by frame for nobody: 0.55 of a core for software VP9 at
// 1080p60 on the X399, heat on the boards. After 5 s hidden, a media source
// video that plays with sound stops decoding its pictures; the sound and the
// clock go on. Shown again, the video track is given again from the key
// frame before the current time. Not while something asks for its pictures
// (Picture in Picture draws them while its tab is hidden, a canvas may), and
// not for the DASH player. SUMMIT_HIDDEN_VIDEO=1 keeps decoding.
static bool suspendsHiddenVideoHaiku()
{
    static const bool enabled = [] {
        const char* value = getenv("SUMMIT_HIDDEN_VIDEO");
        return !value || strcmp(value, "1");
    }();
    return enabled;
}

void MediaPlayerPrivateHaikuMSE::setPageIsVisible(bool visible)
{
    if (visible == m_pageVisibleHaiku)
        return;
    m_pageVisibleHaiku = visible;
    if (visible) {
        m_hiddenVideoTimerHaiku.stop();
        resumeHiddenVideoHaiku();
        return;
    }
    m_hiddenSinceHaiku = MonotonicTime::now();
    if (suspendsHiddenVideoHaiku())
        m_hiddenVideoTimerHaiku.startRepeating(1_s);
}

void MediaPlayerPrivateHaikuMSE::hiddenVideoTimerFiredHaiku()
{
    if (m_pageVisibleHaiku || !m_videoRenderer || m_videoRenderer->isSuspendedHaiku()) {
        m_hiddenVideoTimerHaiku.stop();
        return;
    }
    auto now = MonotonicTime::now();
    if (m_dash || !m_mediaSourcePrivate || m_paused || !hasVideo() || !hasAudio()
        || now - m_hiddenSinceHaiku < 5_s || now - m_lastFrameRequestHaiku < 3_s)
        return;
    m_videoRenderer->setSuspendedHaiku(true);
    m_hiddenVideoTimerHaiku.stop();
}

void MediaPlayerPrivateHaikuMSE::resumeHiddenVideoHaiku()
{
    if (!m_videoRenderer || !m_videoRenderer->isSuspendedHaiku())
        return;
    m_videoRenderer->setSuspendedHaiku(false);
    // Still hidden (pictures were asked for): look again later.
    if (!m_pageVisibleHaiku && suspendsHiddenVideoHaiku())
        m_hiddenVideoTimerHaiku.startRepeating(1_s);
    if (RefPtr mediaSource = m_mediaSourcePrivate) {
        for (auto& buffer : mediaSource->sourceBuffers()) {
            if (buffer->platformType() == MediaPlatformType::Haiku)
                static_cast<SourceBufferPrivateHaiku&>(buffer.get()).reenqueueVideoHaiku();
        }
    }
}

void MediaPlayerPrivateHaikuMSE::resolveSeekWhenShown(MediaTime seekTime, unsigned generation, MonotonicTime since)
{
    if (generation != m_seekGeneration || !m_seekPromise)
        return;
    // Give up waiting after a second in case no picture comes (no decoder).
    if (hasVideo() && m_videoRenderer && !m_videoRenderer->hasFrameSinceFlush() && !m_videoRenderer->isSuspendedHaiku() && MonotonicTime::now() - since < 1_s) {
        RunLoop::mainSingleton().dispatchAfter(10_ms, [weakThis = WeakPtr { *this }, seekTime, generation, since] {
            if (RefPtr protectedThis = weakThis.get())
                protectedThis->resolveSeekWhenShown(seekTime, generation, since);
        });
        return;
    }
    MSE_TRACE("seek shown at %.3f after %.1f ms\n", seekTime.toDouble(), (MonotonicTime::now() - since).milliseconds());
    if (auto seekPromise = std::exchange(m_seekPromise, std::nullopt))
        seekPromise->resolve(seekTime);
}

void MediaPlayerPrivateHaikuMSE::setVolume(float volume)
{
    m_volume = volume;
    if (m_audioRenderer)
        m_audioRenderer->setVolume(volume);
}

void MediaPlayerPrivateHaikuMSE::setMuted(bool muted)
{
    m_muted = muted;
    if (m_audioRenderer)
        m_audioRenderer->setMuted(muted);
}

MediaPlayer::ReadyState MediaPlayerPrivateHaikuMSE::readyState() const
{
    return m_dash ? m_dashReadyState : m_mediaSourcePrivate ? m_mediaSourcePrivate->mediaPlayerReadyState() : MediaPlayer::ReadyState::HaveNothing;
}

void MediaPlayerPrivateHaikuMSE::readyStateFromMediaSourceChanged()
{
    MSE_TRACE("readyState %d\n", int(readyState()));
    if (RefPtr player = m_player.get())
        player->readyStateChanged();
    updatePlaybackState();
}

void MediaPlayerPrivateHaikuMSE::characteristicsFromMediaSourceChanged()
{
    if (RefPtr player = m_player.get())
        player->characteristicChanged();
}

void MediaPlayerPrivateHaikuMSE::seekableRangesFromMediaSourceChanged()
{
    if (RefPtr player = m_player.get())
        player->seekableTimeRangesChanged();
}

void MediaPlayerPrivateHaikuMSE::mediaSourceHasRetrievedAllData()
{
    setNetworkState(MediaPlayer::NetworkState::Loaded);
    updatePlaybackState();
}

const PlatformTimeRanges& MediaPlayerPrivateHaikuMSE::buffered() const
{
    if (m_dash) {
        m_dashBuffered = { };
        if (m_dash->hasCurrentData() && m_dash->bufferedEnd() > m_dash->bufferedStart())
            m_dashBuffered.add(MediaTime::createWithDouble(m_dash->bufferedStart()), MediaTime::createWithDouble(m_dash->bufferedEnd()));
        return m_dashBuffered;
    }
    // HTMLMediaElement asks the MediaSource for buffered ranges.
    return PlatformTimeRanges::emptyRanges();
}

MediaTime MediaPlayerPrivateHaikuMSE::minTimeSeekable() const
{
    return m_dash ? MediaTime::createWithDouble(m_dash->seekableStart()) : MediaTime::zeroTime();
}
MediaTime MediaPlayerPrivateHaikuMSE::maxTimeSeekable() const
{
    return m_dash ? MediaTime::createWithDouble(m_dash->seekableEnd()) : duration();
}
const PlatformTimeRanges& MediaPlayerPrivateHaikuMSE::seekable() const
{
    if (!m_dash) return MediaPlayerPrivateInterface::seekable();
    m_dashSeekable = { };
    if (m_dash->hasMetadata() && m_dash->seekableEnd() > m_dash->seekableStart())
        m_dashSeekable.add(minTimeSeekable(), maxTimeSeekable());
    return m_dashSeekable;
}

void MediaPlayerPrivateHaikuMSE::updateDuration(const MediaTime& duration)
{
    if (m_duration == duration)
        return;
    m_duration = duration;
    if (RefPtr player = m_player.get())
        player->durationChanged();
}

void MediaPlayerPrivateHaikuMSE::notifyActiveSourceBuffersChanged()
{
    if (RefPtr player = m_player.get())
        player->activeSourceBuffersChanged();
}

void MediaPlayerPrivateHaikuMSE::setNetworkState(MediaPlayer::NetworkState state)
{
    if (state == m_networkState)
        return;
    m_networkState = state;
    if (RefPtr player = m_player.get())
        player->networkStateChanged();
}

void MediaPlayerPrivateHaikuMSE::updatePlaybackState()
{
    RefPtr mediaSource = m_mediaSourcePrivate;
    bool run = !m_paused && rate() > 0 && !m_pendingSeek && (m_dash ? !m_dash->isStopped() && m_dash->hasMetadata() : bool(mediaSource));
    run = run && m_networkState != MediaPlayer::NetworkState::DecodeError;
#if ENABLE(ENCRYPTED_MEDIA)
    run = run && !m_waitingForKey;
#endif
    auto now = currentTime();
    auto mediaDuration = duration();
    bool atDurationEnd = !m_pendingSeek && mediaDuration.isValid() && !mediaDuration.isIndefinite()
        && !mediaDuration.isPositiveInfinite() && now >= mediaDuration;
    // HTML can notice endedPlayback() and pause the engine before its next
    // timer tick. The final position notification is still required to fire
    // the DOM ended event. An open MSE at its buffered edge is only stalled.
    bool reachedEnd = atDurationEnd && (m_dash ? m_dash->hasEnded() : mediaSource && mediaSource->isEnded());
    bool announceEnd = reachedEnd && !m_reachedEnd;
    m_reachedEnd = reachedEnd;
    if (run) {
        if (atDurationEnd) {
            run = false;
        } else if (m_clock.isRunning())
            run = m_dash ? m_dash->hasCurrentData() && m_dash->bufferedEnd() > now.toDouble() : mediaSource->hasFutureTime(now, MediaTime::zeroTime());
        else {
            run = m_dash ? m_dash->hasCurrentData() && (m_dash->bufferedEnd() - now.toDouble() >= 0.1 || m_dash->hasEnded()) : mediaSource->hasFutureTime(now, MediaTime(1, 10));
            // Preroll: start the clock once the picture at this position has
            // been decoded, or every frame decoded meanwhile arrives late and
            // is dropped. Give up waiting after a second in case no decoder
            // can be made for the video.
            if (run && hasVideo() && (!m_videoRenderer || (!m_videoRenderer->hasFrameSinceFlush() && !m_videoRenderer->isSuspendedHaiku()))) {
                if (!m_prerollStartedAt)
                    m_prerollStartedAt = MonotonicTime::now();
                if (MonotonicTime::now() - m_prerollStartedAt < 1_s)
                    run = false;
            }
        }
    }
    if (run || m_paused)
        m_prerollStartedAt = { };
    if (run != m_clock.isRunning()) {
        if (run)
            m_clock.start();
        else
            m_clock.stop();
        bool stalled = !run && !m_paused && !m_pendingSeek;
        MSE_TRACE("clock %s at %.3f%s\n", run ? "started" : "stopped", currentTime().toDouble(), stalled ? (reachedEnd ? " (end)" : " (stalled)") : "");
        if (stalled != m_stalled) {
            m_stalled = stalled;
            if (!announceEnd) {
                if (RefPtr player = m_player.get())
                    player->timeChanged();
            }
        }
    }
    if (m_audioRenderer)
        m_audioRenderer->setPlaying(run);
    if (announceEnd) {
        if (RefPtr player = m_player.get())
            player->timeChanged();
    }

    // Loads and seeks pump on completion. At a fixed position we only
    // need another batch of queued packets, or a live playlist refresh.
    bool needsTimer = !m_paused && rate() > 0;
    if (m_dash)
        needsTimer = !m_dash->isStopped() && (needsTimer || m_dash->isLive() || m_dash->hasEnqueueablePackets());
    if (needsTimer && !m_playbackTimer.isActive())
        m_playbackTimer.startRepeating(50_ms);
    else if (!needsTimer && m_playbackTimer.isActive())
        m_playbackTimer.stop();
}

void MediaPlayerPrivateHaikuMSE::playbackTimerFired()
{
    Ref protectedThis { *this };
    if (m_dash) {
        m_dash->tick(currentTime().toDouble(), MonotonicTime::now().secondsSinceEpoch().value());
        dashChanged();
    } else
        updatePlaybackState();
    if (mseTraceEnabled() && m_videoRenderer && ++m_statsTicks >= 100) {
        m_statsTicks = 0;
        MSE_TRACE("stats time=%.2f presented=%u dropped=%u running=%d\n", currentTime().toDouble(),
            m_videoRenderer->presentedFrames(), m_videoRenderer->droppedFrames(), m_clock.isRunning());
    }
}

void MediaPlayerPrivateHaikuMSE::dashRendererReady()
{
    if (m_dash)
        updatePlaybackState();
}

void MediaPlayerPrivateHaikuMSE::audioOutputFormatChanged(HaikuMSEAudioRenderer* renderer)
{
    if (m_audioRenderer.get() == renderer)
        renderer->outputFormatChanged();
}

void MediaPlayerPrivateHaikuMSE::decodingFailed()
{
    setNetworkState(MediaPlayer::NetworkState::DecodeError);
    updatePlaybackState();
}

void MediaPlayerPrivateHaikuMSE::videoFrameAvailable()
{
    if (!m_videoRenderer)
        return;
    RefPtr player = m_player.get();
    if (!player)
        return;
    auto size = m_videoRenderer->lastPresentedFrame().size;
    if (!size.isEmpty() && FloatSize(size) != m_naturalSize) {
        m_naturalSize = FloatSize(size);
        player->sizeChanged();
    }
    if (m_dash)
        dashChanged();
    else if (!m_clock.isRunning() && !m_paused)
        updatePlaybackState();
    if (!m_announcedFirstFrame) {
        m_announcedFirstFrame = true;
        MSE_TRACE("first video frame %dx%d at %.3f\n", size.width(), size.height(), currentTime().toDouble());
        player->firstVideoFrameAvailable();
    }
#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
    if (m_layerBufferProxy && m_layerBufferProxy->isValid())
        return;
#endif
    player->repaint();
}

#if defined(HAIKU_MSE_COMPOSITED_VIDEO)
void MediaPlayerPrivateHaikuMSE::setPlatformLayerBufferProxy(Ref<CoordinatedPlatformLayerBufferProxy>&& proxy)
{
    m_layerBufferProxy = proxy.copyRef();
    videoRenderer().setLayerBufferProxy(proxy.copyRef());
    MSE_TRACE("video goes to the compositor\n");
    if (auto image = videoRenderer().currentFrame()) {
        if (RefPtr nativeImage = NativeImage::create(WTF::move(image)))
            proxy->setInitialDisplayBuffer(CoordinatedPlatformLayerBufferNativeImage::create(nativeImage.releaseNonNull(), nullptr));
    }
}
#endif

void MediaPlayerPrivateHaikuMSE::paint(GraphicsContext& context, const FloatRect& rect)
{
    if (context.paintingDisabled() || !m_videoRenderer)
        return;
#if USE(SKIA)
    auto image = m_videoRenderer->currentFrame();
    if (!image)
        return;
    if (auto frame = NativeImage::create(WTF::move(image)))
        context.drawNativeImage(*frame, rect, FloatRect({ }, frame->size()));
#else
    UNUSED_PARAM(rect);
#endif
}

#if USE(SKIA)
RefPtr<NativeImage> MediaPlayerPrivateHaikuMSE::nativeImageForCurrentTime()
{
    // Someone wants the pictures (Picture in Picture, a canvas): a hidden
    // page's video is decoded again.
    m_lastFrameRequestHaiku = MonotonicTime::now();
    if (m_videoRenderer && m_videoRenderer->isSuspendedHaiku())
        resumeHiddenVideoHaiku();
    if (!m_videoRenderer)
        return nullptr;
    auto image = m_videoRenderer->currentFrame();
    if (!image)
        return nullptr;
    if (image->uniqueID() == m_readerSourceID && m_readerImage)
        return m_readerImage;
    // With its alpha bytes set: decoders leave them undefined in B_RGB32,
    // and texImage2D copies them into the texture.
    SkPixmap source;
    if (!image->peekPixels(&source) || source.colorType() != kBGRA_8888_SkColorType)
        return NativeImage::create(WTF::move(image));
    auto info = source.info().makeAlphaType(kOpaque_SkAlphaType);
    auto pixels = SkData::MakeUninitialized(source.rowBytes() * source.height());
    auto* from = static_cast<const uint32_t*>(source.addr());
    auto* to = static_cast<uint32_t*>(pixels->writable_data());
    for (size_t i = 0, count = source.rowBytes() / 4 * source.height(); i < count; ++i)
        to[i] = from[i] | 0xff000000;
    m_readerSourceID = image->uniqueID();
    m_readerImage = NativeImage::create(SkImages::RasterFromData(info, WTF::move(pixels), source.rowBytes()));
    return m_readerImage;
}
#endif

std::optional<VideoFrameMetadata> MediaPlayerPrivateHaikuMSE::videoFrameMetadata()
{
    if (!m_videoRenderer)
        return std::nullopt;
    auto frame = m_videoRenderer->lastPresentedFrame();
    if (!frame.count || frame.count == m_lastMetadataFrames)
        return std::nullopt;
    m_lastMetadataFrames = frame.count;
    VideoFrameMetadata metadata;
    metadata.width = frame.size.width();
    metadata.height = frame.size.height();
    metadata.presentedFrames = frame.count;
    metadata.mediaTime = fromMicroseconds(frame.pts).toDouble();
    metadata.presentationTime = MonotonicTime::now().secondsSinceEpoch().seconds();
    metadata.expectedDisplayTime = metadata.presentationTime;
    return metadata;
}

ColorSpace MediaPlayerPrivateHaikuMSE::colorSpace()
{
    return ColorSpace::SRGB();
}

String MediaPlayerPrivateHaikuMSE::engineDescription() const
{
    // JSON for the browser's debugging tools (WebProcessDiagnosticsHaiku.cpp).
    auto object = JSON::Object::create();
    object->setString("engine"_s, m_dash ? (m_dash->isHLS() ? "Haiku MSE (HLS)"_s : "Haiku MSE (DASH)"_s) : "Haiku MSE"_s);
    auto size = naturalSize();
    object->setInteger("naturalWidth"_s, static_cast<int>(size.width()));
    object->setInteger("naturalHeight"_s, static_cast<int>(size.height()));
    object->setBoolean("paused"_s, m_paused);
    object->setBoolean("stalled"_s, m_stalled);
    object->setBoolean("playbackTimerActive"_s, m_playbackTimer.isActive());
    if (m_videoRenderer) {
        auto decoder = m_videoRenderer->decoderInfo();
        auto video = JSON::Object::create();
        video->setString("decoder"_s, String::fromUTF8(decoder.name.c_str()));
        video->setString("decoderShortName"_s, String::fromUTF8(decoder.shortName.c_str()));
        video->setBoolean("namedAddOn"_s, decoder.namedAddOn);
        video->setInteger("decoderStatus"_s, decoder.status);
        video->setInteger("decodedWidth"_s, decoder.size.width());
        video->setInteger("decodedHeight"_s, decoder.size.height());
        video->setString("pixelFormat"_s, String::fromLatin1(decoder.pixelFormat));
        video->setInteger("decoderSetups"_s, decoder.setups);
        video->setDouble("lastSetupMs"_s, decoder.setupMs);
        video->setInteger("presentedFrames"_s, m_videoRenderer->presentedFrames());
        video->setInteger("droppedFrames"_s, m_videoRenderer->droppedFrames());
        video->setInteger("unshownFrames"_s, m_videoRenderer->unshownFrames());
        object->setObject("video"_s, WTF::move(video));
    }
    object->setBoolean("audio"_s, !!m_audioRenderer);
    object->setBoolean("muted"_s, m_muted);
    object->setDouble("volume"_s, m_volume);
    if (m_audioRenderer)
        object->setObject("audioOutput"_s, m_audioRenderer->diagnostics());
    if (m_dash)
        object->setDouble("dashSelectedBandwidth"_s, m_dash->selectedBandwidth());
    return object->toJSONString();
}

std::optional<VideoPlaybackQualityMetrics> MediaPlayerPrivateHaikuMSE::videoPlaybackQualityMetrics()
{
    if (!m_mediaSourcePrivate && !m_dash)
        return std::nullopt;
    unsigned presented = m_videoRenderer ? m_videoRenderer->presentedFrames() : 0;
    unsigned dropped = m_videoRenderer ? m_videoRenderer->droppedFrames() : 0;
    return VideoPlaybackQualityMetrics {
        presented + dropped,
        dropped,
        0,
        0,
        0,
    };
}

// #pragma mark - MediaSourcePrivateHaiku

Ref<MediaSourcePrivateHaiku> MediaSourcePrivateHaiku::create(MediaPlayerPrivateHaikuMSE& player, MediaSourcePrivateClient& client)
{
    Ref source = adoptRef(*new MediaSourcePrivateHaiku(player, client));
    client.setPrivateAndOpen(source.copyRef());
    return source;
}

MediaSourcePrivateHaiku::MediaSourcePrivateHaiku(MediaPlayerPrivateHaikuMSE& player, MediaSourcePrivateClient& client)
    : MediaSourcePrivate(client)
    , m_player(player)
{
}

MediaSourcePrivateHaiku::~MediaSourcePrivateHaiku() = default;

RefPtr<MediaPlayerPrivateInterface> MediaSourcePrivateHaiku::player() const
{
    return m_player.get();
}

void MediaSourcePrivateHaiku::setPlayer(MediaPlayerPrivateInterface* player)
{
    m_player = downcast<MediaPlayerPrivateHaikuMSE>(player);
}

MediaSourcePrivate::AddStatus MediaSourcePrivateHaiku::addSourceBuffer(const ContentType& contentType, const MediaSourceConfiguration&, RefPtr<SourceBufferPrivate>& outPrivate)
{
    MediaEngineSupportParameters parameters {
        .platformType = PlatformMediaDecodingType::MediaSource,
        .type = contentType
    };
    if (MediaPlayerPrivateHaikuMSE::supportsType(parameters) == MediaPlayer::SupportsType::IsNotSupported)
        return AddStatus::NotSupported;
    MSE_TRACE("addSourceBuffer %s\n", reinterpret_cast<const char*>(makeUTF8CString(contentType.raw()).data()));
    {
        Locker locker { m_lock };
        m_sourceBuffers.append(SourceBufferPrivateHaiku::create(*this, contentType));
        outPrivate = m_sourceBuffers.last();
    }
    outPrivate->setMediaSourceDuration(duration());
    return AddStatus::Ok;
}

void MediaSourcePrivateHaiku::durationChanged(const MediaTime& duration)
{
    MediaSourcePrivate::durationChanged(duration);
    callOnMainThread([weakPlayer = m_player, duration] {
        if (RefPtr player = weakPlayer.get())
            player->updateDuration(duration);
    });
}

void MediaSourcePrivateHaiku::notifyActiveSourceBuffersChanged()
{
    if (RefPtr player = m_player.get())
        player->notifyActiveSourceBuffersChanged();
}

// #pragma mark - SourceBufferPrivateHaiku

Ref<SourceBufferPrivateHaiku> SourceBufferPrivateHaiku::create(MediaSourcePrivateHaiku& parent, const ContentType& type)
{
    return adoptRef(*new SourceBufferPrivateHaiku(parent, type));
}

SourceBufferPrivateHaiku::SourceBufferPrivateHaiku(MediaSourcePrivateHaiku& parent, const ContentType& type)
    : SourceBufferPrivate(parent)
#if !RELEASE_LOG_DISABLED
    , m_logger(parent.haikuPlayer()->mediaPlayerLogger())
    , m_logIdentifier(parent.haikuPlayer()->mediaPlayerLogIdentifier())
#endif
{
    configureParser(type);
    m_parser.onInitSegment = [this](SummitMP4::InitSegment&& segment) { didParseInitializationSegment(WTF::move(segment)); };
    m_parser.onSample = [this](SummitMP4::Sample&& sample) { didParseSample(WTF::move(sample)); };
#if ENABLE(ENCRYPTED_MEDIA)
    m_parser.onProtectionSystemHeaders = [this](std::vector<uint8_t>&& headers) {
        if (RefPtr player = this->player()) player->initializationDataEncountered(WTF::move(headers));
    };
#endif
}

void SourceBufferPrivateHaiku::configureParser(const ContentType& type)
{
    auto container = type.containerType().convertToASCIILowercase();
    m_parserNeedsEndFlush = false;
    if (container == "video/mp2t"_s) {
        m_mpegTSParser = std::make_unique<SummitMPEGTS::Parser>();
        m_mpegTSParser->onInitSegment = [this](SummitMP4::InitSegment&& segment) { didParseInitializationSegment(WTF::move(segment)); };
        m_mpegTSParser->onSample = [this](SummitMP4::Sample&& sample) { didParseSample(WTF::move(sample)); };
    } else
        m_mpegTSParser = nullptr;
    if (container == "audio/aac"_s || container == "audio/mpeg"_s) {
        m_mpegAudioParser = std::make_unique<SummitMPEGAudio::Parser>(container == "audio/aac"_s
            ? SummitMPEGAudio::Parser::Format::ADTS : SummitMPEGAudio::Parser::Format::MPEG);
        m_mpegAudioParser->onInitSegment = [this](SummitMP4::InitSegment&& segment) { didParseInitializationSegment(WTF::move(segment)); };
        m_mpegAudioParser->onSample = [this](SummitMP4::Sample&& sample) { didParseSample(WTF::move(sample)); };
    } else
        m_mpegAudioParser = nullptr;
#if USE(LIBWEBRTC)
    if (container == "video/webm"_s || container == "audio/webm"_s) {
        m_webmParser = std::make_unique<SummitWebM::Parser>();
        m_webmParser->onInitSegment = [this](SummitMP4::InitSegment&& segment) { didParseInitializationSegment(WTF::move(segment)); };
        m_webmParser->onSample = [this](SummitMP4::Sample&& sample) { didParseSample(WTF::move(sample)); };
    } else
        m_webmParser = nullptr;
#endif
}

SourceBufferPrivateHaiku::~SourceBufferPrivateHaiku() = default;

#if !RELEASE_LOG_DISABLED
WTFLogChannel& SourceBufferPrivateHaiku::logChannel() const
{
    return LogMediaSource;
}
#endif

RefPtr<MediaPlayerPrivateHaikuMSE> SourceBufferPrivateHaiku::player() const
{
    RefPtr mediaSource = dynamicDowncast<MediaSourcePrivateHaiku>(m_mediaSource.get());
    return mediaSource ? mediaSource->haikuPlayer() : nullptr;
}

Ref<MediaPromise> SourceBufferPrivateHaiku::appendInternal(Ref<SharedBuffer>&& data)
{
    bool ok = !m_parseFailed;
    data->forEachSegment([&](std::span<const uint8_t> segment) {
        if (ok) {
            if (m_mpegTSParser) {
                m_parserNeedsEndFlush = true;
                ok = m_mpegTSParser->append(segment.data(), segment.size());
            } else if (m_mpegAudioParser)
                ok = m_mpegAudioParser->append(segment.data(), segment.size());
#if USE(LIBWEBRTC)
            else if (m_webmParser)
                ok = m_webmParser->append(segment.data(), segment.size());
#endif
            else
                ok = m_parser.append(segment.data(), segment.size());
        }
    });
#if USE(LIBWEBRTC)
    if (ok && m_webmParser)
        m_webmParser->flushPendingSamples();
#endif
    if (!ok || m_parseFailed) {
        MSE_TRACE("append of %zu bytes could not be parsed\n", data->size());
        m_parseFailed = true;
        return MediaPromise::createAndReject(PlatformMediaError::ParsingError);
    }
    return MediaPromise::createAndResolve();
}

Ref<MediaPromise> SourceBufferPrivateHaiku::finishParsingInternal()
{
    if (m_parseFailed || (m_mpegTSParser && !m_mpegTSParser->finish()) || m_parseFailed) {
        m_parseFailed = true;
        return MediaPromise::createAndReject(PlatformMediaError::ParsingError);
    }
    // Keep the barrier until reset/changeType. A synchronous reopen can race
    // this parse completion while its samples are still crossing dispatchers.
    return MediaPromise::createAndResolve();
}

void SourceBufferPrivateHaiku::resetParserTimestampOffsetInternal()
{
    if (m_mpegTSParser && !m_mpegTSParser->resetTimestampOffset())
        m_parseFailed = true;
}

void SourceBufferPrivateHaiku::resetParserStateInternal()
{
    m_parserNeedsEndFlush = false;
    m_audioPreroll.clear();
    m_parser.reset();
    if (m_pendingType)
        configureParser(*std::exchange(m_pendingType, std::nullopt));
    else {
        if (m_mpegTSParser)
            m_mpegTSParser->reset();
        if (m_mpegAudioParser)
            m_mpegAudioParser->reset();
#if USE(LIBWEBRTC)
        if (m_webmParser)
            m_webmParser->reset();
#endif
    }
    m_parseFailed = false;
}

bool SourceBufferPrivateHaiku::canSwitchToType(const ContentType& contentType)
{
    MediaEngineSupportParameters parameters {
        .platformType = PlatformMediaDecodingType::MediaSource,
        .type = contentType
    };
    if (MediaPlayerPrivateHaikuMSE::supportsType(parameters) == MediaPlayer::SupportsType::IsNotSupported)
        return false;
    m_pendingType = contentType.isolatedCopy();
    return true;
}

void SourceBufferPrivateHaiku::didParseInitializationSegment(SummitMP4::InitSegment&& init)
{
    m_audioPreroll.clear();
    InitializationSegment segment;
    segment.duration = init.duration && init.movieTimescale ? MediaTime(int64_t(init.duration), init.movieTimescale) : MediaTime::invalidTime();
    auto previous = std::exchange(m_configurations, { });
    for (auto& track : init.tracks) {
        if (!track.timescale)
            continue;
        // Players append the same initialization segment again after seeks
        // and quality switches. Keeping its configuration keeps the decoder.
        RefPtr existing = previous.get(track.id);
        Ref configuration = existing && sameDecoding(existing->info, track) ? existing.releaseNonNull() : HaikuTrackConfiguration::create(track);
        m_configurations.set(track.id, configuration.copyRef());
        MSE_TRACE("init segment track=%u %s %ux%u %u Hz %u channels config=%zu\n", track.id, track.codec.c_str(),
            track.width, track.height, track.sampleRate, track.channels, track.codecConfig.size());
        if (track.kind == SummitMP4::TrackInfo::Kind::Video) {
            segment.videoTracks.append({ MediaDescriptionHaiku::create(track), VideoTrackPrivateHaiku::create(track.id) });
            if (!m_videoTrackID)
                m_videoTrackID = track.id;
        } else if (track.kind == SummitMP4::TrackInfo::Kind::Audio) {
            segment.audioTracks.append({ MediaDescriptionHaiku::create(track), AudioTrackPrivateHaiku::create(track.id) });
            if (!m_audioTrackID)
                m_audioTrackID = track.id;
        }
    }
    SourceBufferPrivate::didReceiveInitializationSegment(WTF::move(segment));
#if ENABLE(ENCRYPTED_MEDIA)
    if (RefPtr player = this->player()) {
        player->initializationDataEncountered(WTF::move(init.protectionSystemHeaders));
        for (auto& keyID : init.webmKeyIDs)
            player->initializationDataEncountered(std::vector<uint8_t>(keyID.begin(), keyID.end()), "webm"_s);
    }
#endif
}

void SourceBufferPrivateHaiku::didParseSample(SummitMP4::Sample&& sample)
{
    if (m_parseFailed)
        return;
    RefPtr configuration = m_configurations.get(sample.trackID);
    if (!configuration)
        return;
    uint32_t timescale = configuration->info.timescale;
    // A short Opus packet can be entirely covered by pre-skip. MSE drops
    // zero-duration or negative-time samples, but the codec still needs them
    // to initialize its state. Keep a bounded prefix with the next audible
    // sample, so seeking and sample removal retain that dependency as well.
    auto pending = m_audioPreroll.find(sample.trackID);
    if (pending != m_audioPreroll.end() && !pending->value.samples.empty()) {
        auto& previous = pending->value.samples.back();
        if (__int128(previous.presentationTime) + previous.duration != sample.presentationTime) {
            m_audioPreroll.remove(pending);
            pending = m_audioPreroll.end();
        }
    }
    if (configuration->info.packetTimedAudio && sample.duration && uint64_t(sample.trimStart) + sample.trimEnd == sample.duration) {
        auto& prefix = m_audioPreroll.ensure(sample.trackID, [] { return PendingAudioPreroll { }; }).iterator->value;
        if (prefix.samples.size() >= 1024 || sample.data.size() > 1024 * 1024 - prefix.bytes) {
            m_parseFailed = true;
            return;
        }
        prefix.bytes += sample.data.size();
        prefix.samples.push_back(WTF::move(sample));
        return;
    }
    std::vector<SummitMP4::Sample> preroll;
    if (pending != m_audioPreroll.end()) {
        preroll = WTF::move(pending->value.samples);
        m_audioPreroll.remove(pending);
    }
    auto flags = sample.isSync ? MediaSample::IsSync : MediaSample::None;
    SourceBufferPrivate::didReceiveSample(MediaSampleHaiku::create(HaikuSampleData::create(WTF::move(sample.data), WTF::move(sample.encryption), WTF::move(preroll)), configuration.releaseNonNull(),
        sample.trackID, MediaTime(sample.presentationTime + sample.trimStart, timescale), MediaTime(sample.decodeTime + sample.trimStart, timescale),
        MediaTime(sample.duration - sample.trimStart - sample.trimEnd, timescale), flags,
        MediaTime(sample.trimStart, timescale), MediaTime(sample.trimEnd, timescale)));
}

void SourceBufferPrivateHaiku::reenqueueVideoHaiku()
{
    ensureOnDispatcher([protectedThis = Ref { *this }] {
        if (protectedThis->m_videoTrackID)
            protectedThis->reenqueSamples(*protectedThis->m_videoTrackID);
    });
}

SourceBufferPrivateHaiku::Renderer SourceBufferPrivateHaiku::rendererForTrack(TrackID trackID) const
{
    if (m_videoTrackID && *m_videoTrackID == trackID)
        return Renderer::Video;
    if (m_audioTrackID && *m_audioTrackID == trackID)
        return Renderer::Audio;
    return Renderer::None;
}

void SourceBufferPrivateHaiku::flush(TrackID trackID)
{
    RefPtr player = this->player();
    if (!player)
        return;
    switch (rendererForTrack(trackID)) {
    case Renderer::Video:
        player->videoRenderer().flush();
        break;
    case Renderer::Audio:
        player->audioRenderer().flush();
        break;
    case Renderer::None:
        break;
    }
}

MediaTime SourceBufferPrivateHaiku::decoderPrerollForTrackID(TrackID trackID) const
{
    RefPtr configuration = m_configurations.get(trackID);
    return configuration ? MediaTime(configuration->info.seekPreRoll, 1000000000) : MediaTime::zeroTime();
}

void SourceBufferPrivateHaiku::enqueueSample(Ref<MediaSample>&& sample, TrackID trackID)
{
    RefPtr player = this->player();
    if (!player)
        return;
    Ref haikuSample = static_cast<MediaSampleHaiku&>(sample.get());
    switch (rendererForTrack(trackID)) {
    case Renderer::Video:
        player->videoRenderer().enqueue(WTF::move(haikuSample));
        break;
    case Renderer::Audio:
        player->audioRenderer().enqueue(WTF::move(haikuSample));
        break;
    case Renderer::None:
        break;
    }
}

void SourceBufferPrivateHaiku::allSamplesInTrackEnqueued(TrackID trackID)
{
    RefPtr player = this->player();
    if (!player)
        return;
    switch (rendererForTrack(trackID)) {
    case Renderer::Video:
        player->videoRenderer().setEndOfStream();
        break;
    case Renderer::Audio:
        player->audioRenderer().setEndOfStream();
        break;
    case Renderer::None:
        break;
    }
}

bool SourceBufferPrivateHaiku::isReadyForMoreSamples(TrackID trackID)
{
    RefPtr player = this->player();
    if (!player)
        return false;
    switch (rendererForTrack(trackID)) {
    case Renderer::Video:
        return player->videoRenderer().isReadyForMore();
    case Renderer::Audio:
        return player->audioRenderer().isReadyForMore();
    case Renderer::None:
        break;
    }
    return true;
}

void SourceBufferPrivateHaiku::notifyClientWhenReadyForMoreSamples(TrackID trackID)
{
    RefPtr player = this->player();
    if (!player)
        return;
    switch (rendererForTrack(trackID)) {
    case Renderer::Video:
        player->videoRenderer().requestReadyNotification(ThreadSafeWeakPtr { *this }, trackID);
        break;
    case Renderer::Audio:
        player->audioRenderer().requestReadyNotification(ThreadSafeWeakPtr { *this }, trackID);
        break;
    case Renderer::None:
        break;
    }
}

void SourceBufferPrivateHaiku::rendererReadyForMoreSamples(TrackID trackID)
{
    ensureOnDispatcher([protectedThis = Ref { *this }, trackID] {
        protectedThis->provideMediaData(trackID);
    });
}

void SourceBufferPrivateHaiku::updateTrackIds(Vector<std::pair<TrackID, TrackID>>&& trackIdPairs)
{
    for (auto& [oldID, newID] : trackIdPairs) {
        if (m_videoTrackID == oldID)
            m_videoTrackID = newID;
        if (m_audioTrackID == oldID)
            m_audioTrackID = newID;
    }
    SourceBufferPrivate::updateTrackIds(WTF::move(trackIdPairs));
}

void SourceBufferPrivateHaiku::removedFromMediaSource()
{
    if (RefPtr player = this->player()) {
        if (m_videoTrackID)
            player->videoRenderer().flush();
        if (m_audioTrackID)
            player->audioRenderer().flush();
    }
    SourceBufferPrivate::removedFromMediaSource();
}

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
