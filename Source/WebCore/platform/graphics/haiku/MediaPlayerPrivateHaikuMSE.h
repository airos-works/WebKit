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

#if ENABLE(MEDIA_SOURCE)

// Media Source Extensions on Haiku.
//
// SourceBufferPrivateHaiku parses appended fragmented MP4 into samples and
// leaves buffering, eviction and seeking to WebCore's SourceBufferPrivate.
// Samples it is asked to enqueue go to a renderer per track: video is decoded
// through Media Kit (so H.264 reaches the NVDEC add-on where it is installed)
// and presented against the player's clock; audio is decoded on its own thread
// and played by a BSoundPlayer that follows the same clock.

#include "ContentType.h"
#include "DashPlaybackHaiku.h"
#include "DashResourceLoaderHaiku.h"
#include "FragmentedMP4ParserHaiku.h"
#include "MPEGAudioParserHaiku.h"
#include "MPEGTSParserHaiku.h"
#include "PlatformTimeRanges.h"
#include "MediaPlayerPrivate.h"
#include "MediaSample.h"
#include "MediaSourcePrivate.h"
#include "SourceBufferPrivate.h"
#if USE(LIBWEBRTC)
#include "WebMParserHaiku.h"
#endif
#include <atomic>
#include <memory>
#include <wtf/Deque.h>
#include <wtf/HashMap.h>
#include <wtf/Lock.h>
#include <wtf/MediaTime.h>
#include <wtf/MonotonicTime.h>
#include <wtf/RefCounted.h>
#include <wtf/RunLoop.h>
#include <wtf/ThreadSafeRefCounted.h>
#include <wtf/WeakPtr.h>

class BBitmap;

namespace WebCore {

class MediaSourcePrivateHaiku;
class HaikuMSEVideoRenderer;
class HaikuMSEAudioRenderer;
class HaikuCencDecryptionContext;

// The codec and container details of one track, shared by every sample that
// came after its initialization segment. A new initialization segment makes a
// new configuration, which is how a renderer notices a quality switch.
class HaikuTrackConfiguration final : public ThreadSafeRefCounted<HaikuTrackConfiguration> {
public:
    static Ref<HaikuTrackConfiguration> create(const SummitMP4::TrackInfo& info) { return adoptRef(*new HaikuTrackConfiguration(info)); }
    const SummitMP4::TrackInfo info;

private:
    explicit HaikuTrackConfiguration(const SummitMP4::TrackInfo& info)
        : info(info)
    {
    }
};

class HaikuSampleData final : public ThreadSafeRefCounted<HaikuSampleData> {
public:
    static Ref<HaikuSampleData> create(std::vector<uint8_t>&& bytes, std::optional<SummitMP4::CencSample>&& encryption = std::nullopt,
        std::vector<SummitMP4::Sample>&& preroll = { })
    { return adoptRef(*new HaikuSampleData(WTF::move(bytes), WTF::move(encryption), WTF::move(preroll))); }
    const std::vector<uint8_t> bytes;
    const std::optional<SummitMP4::CencSample> encryption;
    const std::vector<SummitMP4::Sample> preroll;
    size_t sizeInBytes() const
    {
        size_t size = bytes.size();
        for (auto& packet : preroll)
            size += sizeof(packet) + packet.data.size();
        return size;
    }

private:
    explicit HaikuSampleData(std::vector<uint8_t>&& bytes, std::optional<SummitMP4::CencSample>&& encryption, std::vector<SummitMP4::Sample>&& preroll)
        : bytes(WTF::move(bytes))
        , encryption(WTF::move(encryption))
        , preroll(WTF::move(preroll))
    {
    }
};

class MediaSampleHaiku final : public MediaSample {
public:
    static Ref<MediaSampleHaiku> create(Ref<HaikuSampleData>&& data, Ref<HaikuTrackConfiguration>&& configuration, TrackID trackID,
        const MediaTime& presentationTime, const MediaTime& decodeTime, const MediaTime& duration, SampleFlags flags,
        const MediaTime& trimStart = MediaTime::zeroTime(), const MediaTime& trimEnd = MediaTime::zeroTime())
    {
        return adoptRef(*new MediaSampleHaiku(WTF::move(data), WTF::move(configuration), trackID, presentationTime, decodeTime, duration, flags, trimStart, trimEnd));
    }

    MediaTime presentationTime() const final { return m_presentationTime; }
    MediaTime decodeTime() const final { return m_decodeTime; }
    MediaTime duration() const final { return m_duration; }
    TrackID trackID() const final { return m_trackID; }
    size_t sizeInBytes() const final { return m_data->sizeInBytes() + sizeof(*this); }
    FloatSize presentationSize() const final;
    void offsetTimestampsBy(const MediaTime&) final;
    void setTimestamps(const MediaTime&, const MediaTime&) final;
    Ref<MediaSample> createNonDisplayingCopy() const final;
    Ref<MediaSample> createCopyWithAdjustedStartTime(const MediaTime&) const final;
    bool isDivisable() const final;
    std::pair<RefPtr<MediaSample>, RefPtr<MediaSample>> divide(const MediaTime&, UseEndTime = UseEndTime::DoNotUse) final;
    SampleFlags flags() const final { return m_flags; }
    PlatformSample platformSample() const final { return PlatformSample { static_cast<const MockSampleBox*>(nullptr) }; }
    Type type() const final { return Type::None; }

    const uint8_t* bytes() const { return m_data->bytes.data(); }
    size_t size() const { return m_data->bytes.size(); }
    const std::vector<SummitMP4::Sample>& preroll() const { return m_data->preroll; }
    const HaikuTrackConfiguration& configuration() const { return m_configuration.get(); }
    const MediaTime& trimStart() const { return m_trimStart; }
    const MediaTime& trimEnd() const { return m_trimEnd; }
    MediaTime codedPresentationTime() const { return m_presentationTime - m_trimStart; }
    MediaTime codedDuration() const { return m_duration + m_trimStart + m_trimEnd; }
    const std::optional<SummitMP4::CencSample>& encryption() const { return m_data->encryption; }
    Ref<MediaSampleHaiku> withClearBytes(std::vector<uint8_t>&& bytes) const
    {
        return create(HaikuSampleData::create(WTF::move(bytes)), m_configuration.copyRef(), m_trackID, m_presentationTime, m_decodeTime, m_duration, m_flags, m_trimStart, m_trimEnd);
    }

private:
    MediaSampleHaiku(Ref<HaikuSampleData>&&, Ref<HaikuTrackConfiguration>&&, TrackID, const MediaTime&, const MediaTime&, const MediaTime&, SampleFlags, const MediaTime&, const MediaTime&);

    const Ref<HaikuSampleData> m_data;
    const Ref<HaikuTrackConfiguration> m_configuration;
    TrackID m_trackID;
    MediaTime m_presentationTime;
    MediaTime m_decodeTime;
    MediaTime m_duration;
    SampleFlags m_flags;
    MediaTime m_trimStart;
    MediaTime m_trimEnd;
};

// Media time that advances with the system clock while playback is running.
// Read from the decoder and sound threads, changed on the main thread.
class HaikuMSEClock {
public:
    // Microseconds of media time.
    int64_t now() const;
    bool isRunning() const { return m_running; }
    void start();
    void stop();
    void set(int64_t mediaTime);
    void setRate(double);
    double rate() const { return m_rate; }

private:
    int64_t timeAt(int64_t systemTime) const WTF_REQUIRES_LOCK(m_lock);
    mutable Lock m_lock;
    std::atomic<double> m_rate { 1 };
    int64_t m_base WTF_GUARDED_BY_LOCK(m_lock) { 0 };
    int64_t m_startedAt WTF_GUARDED_BY_LOCK(m_lock) { 0 };
    std::atomic<bool> m_running { false };
};

class MediaPlayerPrivateHaikuMSE final
    : public MediaPlayerPrivateInterface
    , public RefCounted<MediaPlayerPrivateHaikuMSE>
    , public CanMakeWeakPtr<MediaPlayerPrivateHaikuMSE> {
public:
    void ref() const final { RefCounted::ref(); }
    void deref() const final { RefCounted::deref(); }

    explicit MediaPlayerPrivateHaikuMSE(MediaPlayer&);
    ~MediaPlayerPrivateHaikuMSE();

    static void registerMediaEngine(MediaEngineRegistrar);
    static void getSupportedTypes(HashSet<String>&);
    static MediaPlayer::SupportsType supportsType(const MediaEngineSupportParameters&);

    constexpr MediaPlayerType mediaPlayerType() const final { return MediaPlayerType::HaikuMSE; }

    // Used by the source buffers.
    HaikuMSEVideoRenderer& videoRenderer();
    HaikuMSEAudioRenderer& audioRenderer();
    void updateDuration(const MediaTime&);
    void notifyActiveSourceBuffersChanged();
    const HaikuMSEClock& clock() const { return m_clock; }

    // Called on the main thread by the renderers.
    void videoFrameAvailable();
    void dashRendererReady();
    void decodingFailed();
    void audioOutputFormatChanged(HaikuMSEAudioRenderer*);
#if ENABLE(ENCRYPTED_MEDIA)
    HaikuCencDecryptionContext& decryptionContext() const { return m_decryptionContext.get(); }
    void encryptionStateChanged();
    // "cenc" (PSSH boxes) or "webm" (one key ID).
    void initializationDataEncountered(std::vector<uint8_t>&&, ASCIILiteral initDataType = "cenc"_s);
#endif

#if !RELEASE_LOG_DISABLED
    uint64_t mediaPlayerLogIdentifier();
    const Logger& mediaPlayerLogger();
#endif

private:
#if ENABLE(ENCRYPTED_MEDIA)
    void cdmInstanceAttached(CDMInstance&) final;
    void cdmInstanceDetached(CDMInstance&) final;
    void attemptToDecryptWithInstance(CDMInstance&) final;
    bool waitingForKey() const final { return m_waitingForKey; }
    Ref<HaikuCencDecryptionContext> m_decryptionContext;
    RefPtr<CDMInstance> m_cdmInstance;
    bool m_waitingForKey { false };
#endif
    void load(const String&) final;
    void load(const URL&, const LoadOptions&, MediaSourcePrivateClient&) final;
#if ENABLE(MEDIA_STREAM)
    void load(MediaStreamPrivate&) final { }
#endif
    void cancelLoad() final;
    void play() final;
    void pause() final;
    void setRateDouble(double) final;
    double rate() const final { return m_clock.rate(); }
    double effectiveRate() const final { return m_clock.isRunning() ? rate() : 0; }
    bool paused() const final { return m_paused; }
    FloatSize naturalSize() const final;
    bool hasVideo() const final;
    // The video element goes full screen as an element (FULLSCREEN_API).
    bool supportsFullscreen() const final { return true; }
    std::optional<bool> isCrossOrigin(const SecurityOrigin&) const final;
    bool hasAudio() const final;
    void setPageIsVisible(bool) final;
    // A hidden page's video (#209).
    void hiddenVideoTimerFiredHaiku();
    void resumeHiddenVideoHaiku();
    bool m_pageVisibleHaiku { true };
    MonotonicTime m_hiddenSinceHaiku;
    MonotonicTime m_lastFrameRequestHaiku;
    Ref<MediaTimePromise> seekToTarget(const SeekTarget&) final;
    void resolveSeekWhenShown(MediaTime, unsigned generation, MonotonicTime since);
    MediaTime currentTime() const final;
    bool timeIsProgressing() const final;
    MediaTime duration() const final;
    MediaTime maxTimeSeekable() const final;
    MediaTime minTimeSeekable() const final;
    const PlatformTimeRanges& seekable() const final;
    void setVolume(float) final;
    void setMuted(bool) final;
    MediaPlayer::NetworkState networkState() const final { return m_networkState; }
    MediaPlayer::ReadyState readyState() const final;
    void readyStateFromMediaSourceChanged() final;
    void characteristicsFromMediaSourceChanged() final;
    void seekableRangesFromMediaSourceChanged() final;
    void mediaSourceHasRetrievedAllData() final;
    const PlatformTimeRanges& buffered() const final;
    bool didLoadingProgress() const final { return std::exchange(m_dashLoadingProgress, false); }
    void paint(GraphicsContext&, const FloatRect&) final;
#if USE(SKIA)
    // The picture being shown, for WebGL's texImage2D and canvas drawImage.
    RefPtr<NativeImage> nativeImageForCurrentTime() final;
    uint32_t m_readerSourceID { 0 };
    RefPtr<NativeImage> m_readerImage;
#endif
    // requestVideoFrameCallback: a frame that was not reported yet.
    std::optional<VideoFrameMetadata> videoFrameMetadata() final;
    unsigned m_lastMetadataFrames { 0 };
#if USE(COORDINATED_GRAPHICS) && USE(TEXTURE_MAPPER) && USE(SKIA)
    // Frames go straight from the decoder thread to the compositor.
    bool supportsAcceleratedRendering() const final { return true; }
    void setPlatformLayerBufferProxy(Ref<CoordinatedPlatformLayerBufferProxy>&&) final;
    RefPtr<CoordinatedPlatformLayerBufferProxy> platformLayerBufferProxy() const final { return m_layerBufferProxy; }
    RefPtr<CoordinatedPlatformLayerBufferProxy> m_layerBufferProxy;
#endif
    ColorSpace colorSpace() final;
    std::optional<VideoPlaybackQualityMetrics> videoPlaybackQualityMetrics() final;
    // The decoder and its frames, as JSON, for the browser's debugging tools.
    String engineDescription() const final;

    void setNetworkState(MediaPlayer::NetworkState);
    void updatePlaybackState();
    void playbackTimerFired();
    void dashChanged();
    void dashReset(double);
    void enqueueDashSample(unsigned, const SummitMP4::TrackInfo&, SummitMP4::Sample&&, double);

    ThreadSafeWeakPtr<MediaPlayer> m_player;
    RefPtr<MediaSourcePrivateHaiku> m_mediaSourcePrivate;
    std::unique_ptr<HaikuMSEVideoRenderer> m_videoRenderer;
    std::unique_ptr<HaikuMSEAudioRenderer> m_audioRenderer;
    std::unique_ptr<SummitDASH::Player> m_dash;
    RefPtr<DashResourceLoaderHaiku> m_dashLoader;
    std::array<RefPtr<HaikuTrackConfiguration>, 2> m_dashConfigurations;
    mutable PlatformTimeRanges m_dashBuffered;
    mutable PlatformTimeRanges m_dashSeekable;
    mutable bool m_dashLoadingProgress { false };
    MediaPlayer::ReadyState m_dashReadyState { MediaPlayer::ReadyState::HaveNothing };
    bool m_dashAnnouncedMetadata { false };
    double m_dashDecodeTarget { 0 };
    double m_dashReportedEnd { 0 };
    double m_dashSeekableStart { -1 };
    double m_dashSeekableEnd { -1 };
    HaikuMSEClock m_clock;
    RunLoop::Timer m_playbackTimer;
    RunLoop::Timer m_hiddenVideoTimerHaiku;

    MediaTime m_duration { MediaTime::invalidTime() };
    std::optional<SeekTarget> m_pendingSeek;
    std::optional<MediaTimePromise::AutoRejectProducer> m_seekPromise;
    // Seeks so far: a seek resolves once its picture is shown, unless a newer one came.
    unsigned m_seekGeneration { 0 };
    MediaPlayer::NetworkState m_networkState { MediaPlayer::NetworkState::Empty };
    bool m_paused { true };
    bool m_stalled { false };
    bool m_reachedEnd { false };
    bool m_announcedFirstFrame { false };
    unsigned m_statsTicks { 0 };
    MonotonicTime m_prerollStartedAt;
    float m_volume { 1 };
    bool m_muted { false };
    FloatSize m_naturalSize;
};

class MediaSourcePrivateHaiku final : public MediaSourcePrivate {
public:
    static Ref<MediaSourcePrivateHaiku> create(MediaPlayerPrivateHaikuMSE&, MediaSourcePrivateClient&);
    virtual ~MediaSourcePrivateHaiku();

    constexpr MediaPlatformType platformType() const final { return MediaPlatformType::Haiku; }
    RefPtr<MediaPlayerPrivateInterface> player() const final;
    void setPlayer(MediaPlayerPrivateInterface*) final;
    RefPtr<MediaPlayerPrivateHaikuMSE> haikuPlayer() const { return m_player.get(); }

private:
    MediaSourcePrivateHaiku(MediaPlayerPrivateHaikuMSE&, MediaSourcePrivateClient&);

    AddStatus addSourceBuffer(const ContentType&, const MediaSourceConfiguration&, RefPtr<SourceBufferPrivate>&) final;
    void durationChanged(const MediaTime&) final;
    void notifyActiveSourceBuffersChanged() final;

    WeakPtr<MediaPlayerPrivateHaikuMSE> m_player;
};

class SourceBufferPrivateHaiku final : public SourceBufferPrivate {
public:
    static Ref<SourceBufferPrivateHaiku> create(MediaSourcePrivateHaiku&, const ContentType&);
    virtual ~SourceBufferPrivateHaiku();

    constexpr MediaPlatformType platformType() const final { return MediaPlatformType::Haiku; }

    // Called by a renderer, on any thread, when it can take samples again.
    void rendererReadyForMoreSamples(TrackID);
    // The video track's samples again from the key frame before the current
    // time, after the player stopped decoding them for a hidden page (#209).
    void reenqueueVideoHaiku();
    bool requiresParserFlush() const final { return m_parserNeedsEndFlush; }

private:
    SourceBufferPrivateHaiku(MediaSourcePrivateHaiku&, const ContentType&);
    void configureParser(const ContentType&);

    Ref<MediaPromise> appendInternal(Ref<SharedBuffer>&&) final;
    Ref<MediaPromise> finishParsingInternal() final;
    void resetParserStateInternal() final;
    void resetParserTimestampOffsetInternal() final;
    bool canSwitchToType(const ContentType&) final;
    void flush(TrackID) final;
    MediaTime decoderPrerollForTrackID(TrackID) const final;
    void enqueueSample(Ref<MediaSample>&&, TrackID) final;
    void allSamplesInTrackEnqueued(TrackID) final;
    bool isReadyForMoreSamples(TrackID) final;
    void notifyClientWhenReadyForMoreSamples(TrackID) final;
    void updateTrackIds(Vector<std::pair<TrackID, TrackID>>&&) final;
    void removedFromMediaSource() final;

    void didParseInitializationSegment(SummitMP4::InitSegment&&);
    void didParseSample(SummitMP4::Sample&&);
    RefPtr<MediaPlayerPrivateHaikuMSE> player() const;
    enum class Renderer { None, Video, Audio };
    Renderer rendererForTrack(TrackID) const;

#if !RELEASE_LOG_DISABLED
    const Logger& logger() const final { return m_logger.get(); }
    ASCIILiteral logClassName() const final { return "SourceBufferPrivateHaiku"_s; }
    uint64_t logIdentifier() const final { return m_logIdentifier; }
    WTFLogChannel& logChannel() const final;
    const Logger& sourceBufferLogger() const final { return m_logger.get(); }
    uint64_t sourceBufferLogIdentifier() final { return logIdentifier(); }
    const Ref<const Logger> m_logger;
    const uint64_t m_logIdentifier;
#endif

    SummitMP4::Parser m_parser;
    std::unique_ptr<SummitMPEGAudio::Parser> m_mpegAudioParser;
    std::unique_ptr<SummitMPEGTS::Parser> m_mpegTSParser;
    std::atomic<bool> m_parserNeedsEndFlush { false };
    std::optional<ContentType> m_pendingType;
#if USE(LIBWEBRTC)
    std::unique_ptr<SummitWebM::Parser> m_webmParser;
#endif
    bool m_parseFailed { false };
    // Parser track number -> configuration from the latest init segment.
    HashMap<uint64_t, Ref<HaikuTrackConfiguration>> m_configurations;
    struct PendingAudioPreroll {
        std::vector<SummitMP4::Sample> samples;
        size_t bytes { 0 };
    };
    HashMap<uint64_t, PendingAudioPreroll> m_audioPreroll;
    // First track of each kind in this buffer; only those are played.
    std::optional<TrackID> m_videoTrackID;
    std::optional<TrackID> m_audioTrackID;
};

} // namespace WebCore

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::MediaPlayerPrivateHaikuMSE)
static bool isType(const WebCore::MediaPlayerPrivateInterface& player) { return player.mediaPlayerType() == WebCore::MediaPlayerType::HaikuMSE; }
SPECIALIZE_TYPE_TRAITS_END()

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::MediaSourcePrivateHaiku)
static bool isType(const WebCore::MediaSourcePrivate& mediaSource) { return mediaSource.platformType() == WebCore::MediaPlatformType::Haiku; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // ENABLE(MEDIA_SOURCE)
