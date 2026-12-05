/*
 * Copyright (C) 2014, 2025 Igalia S.L.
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
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#pragma once

#if USE(COORDINATED_GRAPHICS)
#include <WebCore/CoordinatedCompositionReason.h>
#include <WebCore/Damage.h>
#include <WebCore/DisplayUpdate.h>
#include <WebCore/FloatRect.h>
#include <WebCore/GLContext.h>
#include <WebCore/IntRect.h>
#include <WebCore/IntSize.h>
#include <WebCore/RunLoopObserver.h>
#include <atomic>
#include <optional>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <skia/gpu/ganesh/GrContextThreadSafeProxy.h>
#include <skia/gpu/ganesh/GrDirectContext.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END
#include <wtf/Atomics.h>
#include <wtf/CheckedPtr.h>
#include <wtf/Noncopyable.h>
#include <wtf/OptionSet.h>
#include <wtf/TZoneMalloc.h>
#include <wtf/ThreadSafeRefCounted.h>
#include <wtf/WorkQueue.h>
#include <wtf/text/CString.h>

class SkCanvas;

namespace WebCore {
class CoordinatedImageBackingStore;
#if USE(TEXTURE_MAPPER)
class TextureMapper;
#endif
class TransformationMatrix;
}

namespace WTF {
enum class Critical : bool;
}

namespace WebKit {
class AcceleratedSurface;
enum class TargetContents : bool;
class CoordinatedSceneState;
class LayerTreeHost;
class WebPage;
struct RenderProcessInfo;

class ThreadedCompositor : public ThreadSafeRefCountedAndCanMakeThreadSafeWeakPtr<ThreadedCompositor> {
    WTF_MAKE_TZONE_ALLOCATED(ThreadedCompositor);
    WTF_MAKE_NONCOPYABLE(ThreadedCompositor);
public:
    static Ref<ThreadedCompositor> create(WebPage&, LayerTreeHost&, CoordinatedSceneState&);
    virtual ~ThreadedCompositor();

    uint64_t surfaceID() const;
    int maxTextureSize() const { return m_maxTextureSize; }
#if PLATFORM(HAIKU)
    // The GL limit of this process's display, learnt by the spare process
    // before its first page or by the first compositor: later compositors
    // make their GL context without making the page wait for it.
    static void noteMaxTextureSizeHaiku(int);
#endif

    void backgroundColorDidChange();
#if PLATFORM(WPE) && ENABLE(WPE_PLATFORM) && (USE(GBM) || OS(ANDROID))
    void preferredBufferFormatsDidChange();
#endif
    void pendingTilesDidChange();
    void preRenderedTilesDidChange();

    void requestCompositionForRenderingUpdate(uint64_t, Function<void()>&&);
    void requestComposition(WebCore::CompositionReason);
    RunLoop* runLoop();

    void invalidate();
    void suspend();
    void resume();
#if PLATFORM(HAIKU)
    void recoverFromStallHaiku(Seconds waited);
#if USE(TEXTURE_MAPPER)
    bool recreateContextHaiku();
    void resumeAfterContextLossHaiku();
    // A page hidden for a while gives back its GPU memory, and gets it again
    // when shown (LayerTreeHost::releaseGraphicsWhileHiddenHaiku()). Main
    // thread; release is refused while a composition is pending.
    bool releaseGraphicsWhileHiddenHaiku(bool releaseContext, Vector<Ref<WebCore::CoordinatedImageBackingStore>>&& images);
    bool restoreGraphicsAfterHiddenHaiku();
#endif
    // When the frame that shows a change made now is due: the one after the
    // last frame whose scene was taken (any thread).
    std::optional<MonotonicTime> nextFrameTimeHaiku(MonotonicTime now) const;
    // When the last frame whose scene was taken was due, and the period of
    // the grid frames keep to; none before the first frame (any thread).
    std::optional<std::pair<MonotonicTime, Seconds>> frameGridHaiku() const;
    // SUMMIT_UPDATE_WAIT_TRACE=1: when the composition that took the page's
    // last rendering update reached each of its steps, for the page's record
    // of what it waited for (LayerTreeHost; main thread, once each).
    struct UpdateCompositionTimesHaiku {
        MonotonicTime requested;
        MonotonicTime tilesReady;
        MonotonicTime started;
        MonotonicTime flushStarted;
        MonotonicTime tileUpdatesStarted;
        MonotonicTime flushed;
        MonotonicTime painted;
        MonotonicTime presented;
        unsigned pendingTilesAtRequest { 0 };
        bool releasedAfterCommit { false };
    };
    UpdateCompositionTimesHaiku takeUpdateCompositionTimesHaiku();
    static bool traceUpdateWaitHaiku();
    // Whether the page's next rendering update may start once a composition
    // has taken the last one's layer state (SUMMIT_OVERLAP_RENDERING), and,
    // set by the page before it asks for a composition, whether this one
    // must wait for the whole frame instead (a forced repaint).
    static bool overlapsRenderingHaiku();
    void setUpdateWaitsForFrameHaiku(bool waits) { m_updateWaitsForFrameHaiku.store(waits); }
#endif

    bool isActive() const;

    std::optional<float> fps() const { return m_fpsCounter.fps.load(); };

    enum class DamagePropagationFlags : uint8_t {
        Unified = 1 << 0,
        UseForCompositing = 1 << 1
    };
    void setDamagePropagationSettings(std::optional<OptionSet<DamagePropagationFlags>>, unsigned rectangleThreshold);
#if ENABLE(DAMAGE_TESTING)
    void enableFrameDamageNotificationForTesting();
#endif

    void fillGLInformation(RenderProcessInfo&&, CompletionHandler<void(RenderProcessInfo&&)>&&);

    void releaseMemory(WTF::Critical);

    // Null with the TextureMapper compositor (air/OS), whose GL context is not Skia's.
    sk_sp<GrContextThreadSafeProxy> threadSafeGrContext() const { return m_threadSafeGrContext; }
#if USE(SUMMIT) && !USE(TEXTURE_MAPPER)
    // After the compositor's GL context is lost (LayerTreeHost::recoverFromContextLossSkia()), main thread: a new
    // context in a new share group, and a new Skia context with it; false when none could be made yet (it tries
    // again). Compositions wait until resumeAfterContextLossSkia().
    bool recreateContextSkia();
    void resumeAfterContextLossSkia();
#endif

private:
    ThreadedCompositor(WebPage&, LayerTreeHost&, CoordinatedSceneState&);

    void startRenderTimer();
    void stopRenderTimer();
    void updateRenderTimer();
    bool isOnlyRenderingUpdatePendingAndWaitingForTiles() const;

    void scheduleUpdateLocked();
    void renderLayerTree();
    TargetContents paintToCurrentGLContext(const OptionSet<WebCore::CompositionReason>&);
#if USE(TEXTURE_MAPPER)
    // air/OS composites with TextureMapper (upstream's GTK and WPE ports now
    // composite with Skia only).
    void paintToTextureMapper(const OptionSet<WebCore::CompositionReason>&);
#endif
    void frameComplete();
#if PLATFORM(HAIKU)
    void renderTargetReleased();
#endif

    void didCompositeRunLoopObserverFired();

    void initializeFPSCounter();
    void updateFPSCounter();
    void updateFPSCounterGeometry();
    WebCore::FloatRect fpsCounterRect() const;
    void drawFPSCounter(SkCanvas&);
    bool drawsOverlay() const;
    WebCore::IntRect takeFPSCounterDamage();
    void recordFrameDamage(WebCore::Damage&&);
    bool damageUsedForCompositing() const;

    const Ref<WorkQueue> m_workQueue;
    CheckedPtr<LayerTreeHost> m_layerTreeHost;
    RefPtr<AcceleratedSurface> m_surface;
    RefPtr<CoordinatedSceneState> m_sceneState;
#if USE(TEXTURE_MAPPER)
    std::unique_ptr<WebCore::GLContext> m_context;
    bool m_flipY { false };
#endif
    sk_sp<GrContextThreadSafeProxy> m_threadSafeGrContext;

    int m_maxTextureSize { 0 };
#if PLATFORM(HAIKU)
    static std::atomic<int> s_maxTextureSizeHaiku;
#endif
    std::atomic<unsigned> m_suspendedCount { 0 };
    WebCore::IntSize m_viewportSize;
    float m_deviceScaleFactor { 1 };

    enum class State {
        Idle,
        Scheduled,
        InProgress,
        ScheduledWhileInProgress,
        Invalidated
    };
    static ASCIILiteral stateToString(State);

    struct {
        mutable Lock lock;
        State state WTF_GUARDED_BY_LOCK(lock) { State::Idle };
        bool isRenderTimerActive WTF_GUARDED_BY_LOCK(lock) { false };
        bool isWaitingForTiles WTF_GUARDED_BY_LOCK(lock) { false };
        OptionSet<WebCore::CompositionReason> reasons WTF_GUARDED_BY_LOCK(lock);
        std::optional<uint64_t> renderingUpdateID WTF_GUARDED_BY_LOCK(lock);
        Function<void()> didCompositeRenderingUpdateFunction WTF_GUARDED_BY_LOCK(lock);
    } m_state;

    RunLoop::Timer m_renderTimer;
#if USE(SUMMIT) && !USE(TEXTURE_MAPPER)
    // The last frame painted collected its damage and has none: nothing on screen changed.
    bool m_frameChangedNothingSummit { false };
#endif
#if PLATFORM(HAIKU)
    Seconds m_minimumFrameInterval;
    MonotonicTime m_lastRenderTimestamp;
    // When the frame the render timer was last started for was due, and when
    // the next one is: frames keep to that grid, so the timer's wake-up delay
    // does not lengthen the period.
    MonotonicTime m_frameDueHaiku;
    MonotonicTime m_nextFrameDueHaiku;
    // The due time of the last frame whose scene was taken, and the period,
    // in seconds, for nextFrameTimeHaiku() and frameGridHaiku().
    std::atomic<double> m_flushedFrameDueHaiku { 0 };
    std::atomic<double> m_frameIntervalHaiku { 0 };
    bool m_isWaitingForRenderTarget WTF_GUARDED_BY_LOCK(m_state.lock) { false };
    MonotonicTime m_renderTargetWaitStartedAt WTF_GUARDED_BY_LOCK(m_state.lock);
    // recoverFromStallHaiku(): when the frame now in progress started, and
    // the main thread's record of its last check.
    MonotonicTime m_inProgressSinceHaiku WTF_GUARDED_BY_LOCK(m_state.lock);
    MonotonicTime m_lastStallCheckHaiku;
    MonotonicTime m_stallCheckPostedAtHaiku;
    std::atomic<bool> m_stallCheckPendingHaiku { false };
    enum class TestStallHaiku : uint8_t { Timer, Late, Frame };
    bool testStallHaiku(TestStallHaiku);
    unsigned m_renderCountHaiku { 0 };
    UpdateCompositionTimesHaiku m_updateTimesHaiku WTF_GUARDED_BY_LOCK(m_state.lock);
    std::atomic<bool> m_updateWaitsForFrameHaiku { false };
#if USE(TEXTURE_MAPPER)
    void warmShaderProgramsHaiku(unsigned remaining, bool waitsForQuiet);
    void contextLostHaiku();
    void testContextLossHaiku();
    bool m_recoveringContextHaiku WTF_GUARDED_BY_LOCK(m_state.lock) { false };
    // Set while a hidden page's GPU memory is given back; renders nothing
    // until restoreGraphicsAfterHiddenHaiku() (m_recoveringContextHaiku is
    // set too, which keeps compositions from being scheduled).
    bool m_releasedWhileHiddenHaiku WTF_GUARDED_BY_LOCK(m_state.lock) { false };
    void trimDriverCachesHaiku();
    bool m_shaderWarmupStartedHaiku { false };
    MonotonicTime m_contextRecoveryStartedHaiku;
    MonotonicTime m_lastFrameSentHaiku;
#endif
#endif
#if USE(TEXTURE_MAPPER)
    std::unique_ptr<WebCore::TextureMapper> m_textureMapper;
#endif
#if USE(SUMMIT) && !USE(TEXTURE_MAPPER)
    bool checkContextLossSkia();
    void contextLostSkia();
    // The share group of the compositor's GL context (PlatformDisplay holds the context for this thread).
    RefPtr<WebCore::GLContextState> m_contextStateSkia;
    bool m_recoveringContextSkia WTF_GUARDED_BY_LOCK(m_state.lock) { false };
    MonotonicTime m_contextLostAtSkia;
#endif

    struct {
        bool exposesFPS { false };
        bool drawsFPS { false };
        Seconds calculationInterval { 1_s };
        MonotonicTime lastCalculationTimestamp;
        unsigned frameCountSinceLastCalculation { 0 };
        int lastFPS { 0 };
        std::atomic<std::optional<float>> fps;

        // On-screen overlay state, only used when drawsFPS is set.
        int displayedFPS { -1 };
        ASCIICString fpsString;
        float backgroundWidth { 0 };
        float backgroundHeight { 0 };
        float textBaseline { 0 };
        WebCore::IntRect lastDrawnRect;
    } m_fpsCounter;

    struct {
        std::optional<OptionSet<DamagePropagationFlags>> flags;
        bool showAccumulatedDamageOverlay { false };
#if ENABLE(DAMAGE_TESTING)
        std::atomic<bool> shouldNotifyFrameDamageForTesting { false };
#endif
    } m_damage;

    const std::unique_ptr<WebCore::RunLoopObserver> m_didCompositeRunLoopObserver;
};

} // namespace WebKit

#endif // USE(COORDINATED_GRAPHICS)

