/*
 * Copyright (C) 2014 Haiku, Inc.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Library General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Library General Public License for more details.
 *
 * You should have received a copy of the GNU Library General Public License
 * aint with this library; see the file COPYING.LIB.  If not, write to
 * the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301, USA.
 */

#ifndef MediaPlayerPrivateHaiku_h
#define MediaPlayerPrivateHaiku_h
#if ENABLE(VIDEO)

#include "MediaDecoderSelectionHaiku.h"
#include "MediaPlayerPrivate.h"

#include <wtf/WeakPtr.h>
#include <atomic>
#include <memory>
#include <optional>

#include <Locker.h>
#if USE(SKIA)
#include <skia/core/SkData.h>
#include <skia/core/SkImage.h>
#endif
#include <MediaDefs.h>
#include <ObjectList.h>
#include <private/netservices/UrlProtocolAsynchronousListener.h>

class BBitmap;
class BDataIO;
class BFile;
class BMediaFile;
class BMediaTrack;
class BSoundPlayer;

namespace WebCore {

// Reads the Media Kit's file formats on a thread of its own (process start).
void prepareMediaEngineTypesHaiku();

class MediaPlayerFactoryHaiku;

class MediaResponseURLs;
class SubstituteVideoDecoderHaiku;
class PlatformMediaResource;

class MediaPlayerPrivate
    : public MediaPlayerPrivateInterface
    , public CanMakeWeakPtr<MediaPlayerPrivate>
    , public RefCounted<MediaPlayerPrivate>
{
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(MediaPlayerPrivate);
public:
        void ref() const final { RefCounted::ref(); }
        void deref() const final { RefCounted::deref(); }


        friend class MediaPlayerFactoryHaiku;

        static void registerMediaEngine(MediaEngineRegistrar);

        MediaPlayerPrivate(MediaPlayer&);
        MediaPlayerPrivate() = delete;

        ~MediaPlayerPrivate();

        void load(const String& url) override;
#if ENABLE(MEDIA_SOURCE)
        void load(const URL& url, const LoadOptions&, MediaSourcePrivateClient&) override;
#endif
#if ENABLE(MEDIA_STREAM)
        // Streams play in MediaPlayerPrivateMediaStreamHaiku.
        void load(MediaStreamPrivate&) override { }
#endif
        void cancelLoad() override;

        void prepareToPlay() override;
        void setPreload(MediaPlayer::Preload) override;

        void play() override;
        void pause() override;

        FloatSize naturalSize() const override;
        bool hasAudio() const override;
        bool hasVideo() const override;
        // The video element goes full screen as an element (FULLSCREEN_API):
        // the controls' full-screen button and webkitEnterFullscreen().
        bool supportsFullscreen() const override { return true; }

        void setPageIsVisible(bool) override;

        WTF::MediaTime duration() const override;
        WTF::MediaTime currentTime() const override;

        Ref<MediaTimePromise> seekToTarget(const SeekTarget&) final;
        bool paused() const override;
        bool ended() const override { return m_ended; }

        void setVolume(float) override;

        MediaPlayer::NetworkState networkState() const override;
        MediaPlayer::ReadyState readyState() const override;

        WTF::MediaTime maxTimeSeekable() const override { return duration(); }

        const PlatformTimeRanges& buffered() const override;
        bool didLoadingProgress() const override;
        // True when the element has a crossorigin attribute and its media
        // passed the CORS check: WebGL and canvas may then read its frames.
        bool didPassCORSAccessCheck() const final;
        // Whether any response the media came from, redirects included, is
        // from another origin than origin's.
        std::optional<bool> isCrossOrigin(const SecurityOrigin&) const final;

        void paint(GraphicsContext&, const FloatRect&) override;
#if USE(SKIA)
        // The picture being shown, for WebGL's texImage2D and canvas
        // drawImage without painting it into a buffer of their own first.
        RefPtr<NativeImage> nativeImageForCurrentTime() override;
#endif
        // requestVideoFrameCallback: a frame that was not reported yet.
        std::optional<VideoFrameMetadata> videoFrameMetadata() override;
        // Frames decoded, and those a newer one replaced before a repaint showed them.
        std::optional<VideoPlaybackQualityMetrics> videoPlaybackQualityMetrics() final;
#if USE(COORDINATED_GRAPHICS) && USE(TEXTURE_MAPPER) && USE(SKIA)
        // Decoded frames go straight to the compositor, so a busy page thread
        // does not hold them back.
        bool supportsAcceleratedRendering() const override { return true; }
        void setPlatformLayerBufferProxy(Ref<CoordinatedPlatformLayerBufferProxy>&&) override;
        RefPtr<CoordinatedPlatformLayerBufferProxy> platformLayerBufferProxy() const override;
#endif
        ColorSpace colorSpace() override;
        // The decoders and the playback state, as JSON, for the browser's
        // debugging tools (WebProcessDiagnosticsHaiku.cpp).
        String engineDescription() const override;

    constexpr MediaPlayerType mediaPlayerType() const final { return MediaPlayerType::Haiku; }
        void setMuted(bool) override;
private:
    private:
        void IdentifyTracks(const String& url);
        // The first picture of a video that does not play yet, decoded on
        // the loading thread before the page hears that the media loaded.
        void decodeFirstFrameHaiku();
        void startVideoPlaybackIfNeeded(bool forSeek = false);
        void startAudioPlaybackIfNeeded();
        void releaseAudioOutput();
        status_t seekAudioLocked(bigtime_t);
        void fillAudioBufferLocked(void*, size_t, bigtime_t);
        bool audioOutputDrainedLocked(bigtime_t now) const;
        bigtime_t audioPresentationTimeLocked(bigtime_t now) const;
        static status_t loadingThread(void* cookie);
        static status_t videoThread(void* cookie);
        void queueVideoFrameRepaint();
        // Called with m_mediaLock held. False when the frame has to be painted.
        bool pushFrameToCompositor();
        // A new picture is in m_frameBuffer (m_mediaLock held): counts it
        // for videoFrameMetadata() and copies it for nativeImageForCurrentTime().
        void didDecodeFrameLocked(bigtime_t mediaTime);
        // Decodes the next picture of m_videoTrack into m_frameBuffer, or
        // as planes into m_framePlanes.
        status_t readVideoFrameHaiku(int64* count, media_header*);
        // Brings m_frameBuffer up to the planes of the last picture, for
        // whatever paints it (m_mediaLock held).
        void updateFrameBufferLocked();
        // The same from the page thread, which does not hold m_mediaLock.
        void updateFrameBufferIfNeeded();
        // NVDEC's pictures as NV12 planes (MediaDecoderSelectionHaiku.h):
        // each is decoded into one of m_planesBuffers that no one else
        // refers to, and becomes m_framePlanes; the compositor takes it as
        // it is. m_frameBuffer gets the picture in RGB only when something
        // paints it. Guarded by m_mediaLock (the loading thread uses them
        // before the page may).
        std::optional<AddOnVideoDecoderHaiku::I420Layout> m_planesLayout;
#if USE(SKIA)
        sk_sp<SkData> m_framePlanes;
        Vector<sk_sp<SkData>> m_planesBuffers;
#endif
        std::atomic<bool> m_frameBufferStale { false };
#if USE(SKIA)
        // Once something reads the frames (WebGL, a canvas), the decoder
        // thread copies each new one while it holds it: reading m_frameBuffer
        // from the page thread can catch the decoder writing the next.
        std::atomic<bool> m_hasFrameReaders { false };
        BLocker m_readerFrameLock;
        sk_sp<SkImage> m_readerFrame;
        // Pixels of the copies, reused once no image refers to them (m_mediaLock).
        Vector<sk_sp<SkData>> m_readerBuffers;
#endif
        std::atomic<unsigned> m_presentedFrames { 0 };
        // The generation the last repaint showed, and frames never shown.
        std::atomic<unsigned> m_lastShownGeneration { 0 };
        std::atomic<unsigned> m_replacedFrames { 0 };
        std::atomic<bigtime_t> m_presentedFrameTime { 0 };
        unsigned m_lastMetadataFrames { 0 };
#if USE(COORDINATED_GRAPHICS) && USE(TEXTURE_MAPPER) && USE(SKIA)
        mutable BLocker m_layerBufferProxyLock;
        RefPtr<CoordinatedPlatformLayerBufferProxy> m_layerBufferProxy;
        // Pixels of the frames handed to the compositor, reused once no image
        // refers to them (m_mediaLock).
        Vector<sk_sp<SkData>> m_compositorBuffers;
#endif


        static void playCallback(void*, void*, size_t,
            const media_raw_audio_format&);

        // engine support
        static void getSupportedTypes(WTF::HashSet<WTF::String>&);
        static MediaPlayer::SupportsType supportsType(const MediaEngineSupportParameters&);

        mutable std::atomic<bool> m_didReceiveData { false }; // Set by StreamingMediaIO's thread.
        BMediaFile* m_mediaFile;
        BMediaFile* m_secondaryMediaFile { nullptr };
        // A downloaded file, or a StreamingMediaIO that fetches as it is read.
        BPositionIO* m_downloadFile { nullptr };
        BPositionIO* m_secondaryDownloadFile { nullptr };
        BMediaTrack* m_audioTrack;
        BMediaTrack* m_videoTrack;
        // Decodes m_videoTrack in place of its own decoder: the Raspberry Pi's
        // add-on, or libavcodec where the track's own cannot (NVDEC and 16
        // reference frames, or a decoder that failed to set up).
        std::unique_ptr<SubstituteVideoDecoderHaiku> m_substituteVideo;
        BMediaFile* m_videoTrackFile { nullptr };
        int m_videoTrackIndex { -1 };
        media_raw_audio_format m_audioFormat { };
        // File audio, under m_mediaLock. A decoder block can span output buffers.
        Vector<uint8_t> m_audioBlock;
        size_t m_audioBlockOffset { 0 };
        size_t m_audioBlockEnd { 0 };
        int64 m_audioNextFrame { 0 };
        int64 m_audioTargetFrame { 0 };
        bool m_audioClockActive { false };
        bigtime_t m_audioLatency { 0 };
        std::optional<bigtime_t> m_audioClockOffset;
        bigtime_t m_audioSubmittedUntil { 0 };
        bool m_mediaTracksReady { false };
        bool m_audioAtEnd { false };
        bool m_videoAtEnd { false };
        BSoundPlayer* m_soundPlayer;
        BBitmap* m_frameBuffer;
        BLocker m_mediaLock;
        PlatformTimeRanges m_buffered;
        // A seek's keyframe preroll runs on the decoder thread, one frame per
        // lock acquisition, so a later seek can replace it without blocking
        // the WebProcess main thread.
        std::atomic<bigtime_t> m_prerollTarget { -1 };
        std::atomic<bool> m_videoSeekStarting { false };
        bigtime_t m_prerollKeyframeTime { 0 };
        unsigned m_prerollFrames { 0 };
        std::atomic<unsigned> m_seekGeneration { 0 };
        std::optional<MediaTimePromise::AutoRejectProducer> m_seekPromise;
        std::atomic<unsigned> m_frameTraceSequence { 0 };
        std::atomic<unsigned> m_lastFrameTracePaintedSequence { 0 };
        std::atomic<bigtime_t> m_lastFrameTraceDecodedAt { 0 };
        std::atomic<bigtime_t> m_lastFrameTraceDecodeDuration { 0 };
        std::atomic<bigtime_t> m_frameTraceRepaintQueuedAt { 0 };
        std::atomic<unsigned> m_frameTraceRepaintQueuedSequence { 0 };
        std::atomic<unsigned> m_videoFrameGeneration { 0 };
        std::atomic<bool> m_videoRepaintQueued { false };
        // The video decoder chosen when playback last started, for
        // engineDescription(); guarded by m_mediaLock.
        std::string m_videoDecoderHaiku;
        bool m_videoDecoderSubstituteHaiku { false };
#if USE(CURL)
        BLocker m_downloadLock;
        void* m_activeDownload { nullptr };
#endif

        MediaPlayer& m_player;
        MediaPlayer::NetworkState m_networkState;
        MediaPlayer::ReadyState m_readyState;

        float m_volume;
        bool m_muted { false };
        std::atomic<float> m_currentTime;
        std::atomic<float> m_duration { 0 };
        std::atomic<bool> m_hasVideo { false };
        std::atomic<bool> m_ended { false };
        std::atomic<bool> m_paused;
        std::atomic<bool> m_abort;
        // preload="none": nothing is decoded before the page plays the media.
        std::atomic<bool> m_preloadNone { false };

        thread_id m_loadingThread;
        thread_id m_videoThread;
        String m_url;
        // The page's, for the requests that fetch the media; read on the page
        // thread when loading starts.
        std::string m_userAgent;
        std::string m_referrer;
        // The page's origin when the element has a crossorigin attribute
        // (MediaCORSPolicy), else empty.
        std::string m_corsOrigin;
        bool m_corsWithCredentials { false };
        // The top-level page's address (MediaRequestContext::firstParty).
        std::string m_firstParty;
        std::atomic<bool> m_didPassCORSAccessCheck { false };
        // Where the media's responses came from (isCrossOrigin()).
        std::shared_ptr<MediaResponseURLs> m_responseURLs;
        // Fetched media is kept in memory in private and Tor windows, else
        // in a temporary file whose name is removed at once (#428).
        bool m_keepMediaInMemory { false };

        // A blob: or data: URL, fetched whole through WebCore into
        // m_prefetched before the loading thread starts (load()).
        bool startPrefetchHaiku(const URL&);
        void didFinishPrefetchHaiku(std::unique_ptr<BPositionIO>&&);
        std::unique_ptr<BPositionIO> m_prefetched;
        RefPtr<PlatformMediaResource> m_prefetchResource;
        unsigned m_prefetchGeneration { 0 };
        bool m_prefetchedHaiku { false };
};


}

#endif
#endif
