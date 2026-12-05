/*
 * Copyright (C) 2011-2025 Apple Inc. All rights reserved.
 * Copyright (C) 2019 Igalia S.L.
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
#include "CallbackID.h"
#include "FrameRenderer.h"
#include "ThreadedCompositor.h"
#include <WebCore/CoordinatedImageBackingStore.h>
#include <WebCore/CoordinatedPlatformLayer.h>
#include <WebCore/FloatPoint.h>
#include <WebCore/GraphicsLayerClient.h>
#include <WebCore/GraphicsLayerFactory.h>
#include <WebCore/PlatformScreen.h>
#include <wtf/CheckedRef.h>
#include <wtf/CompletionHandler.h>
#include <wtf/Forward.h>
#include <wtf/Lock.h>
#include <wtf/OptionSet.h>
#include <wtf/RunLoop.h>
#include <wtf/TZoneMalloc.h>
#include <wtf/WeakRef.h>

#if ENABLE(DAMAGE_TESTING)
#include <WebCore/Region.h>
#endif

namespace WebCore {
class CoordinatedTileManager;
class Damage;
class IntRect;
class IntSize;
class GraphicsLayer;
class GraphicsLayerFactory;
class NativeImage;
}

namespace WebKit {
class CoordinatedSceneState;
class WebPage;
struct RenderProcessInfo;

class LayerTreeHost final : public FrameRenderer, public CanMakeCheckedPtr<LayerTreeHost>, public WebCore::GraphicsLayerFactory, public WebCore::CoordinatedPlatformLayer::Client {
    WTF_MAKE_TZONE_ALLOCATED(LayerTreeHost);
    WTF_OVERRIDE_DELETE_FOR_CHECKED_PTR(LayerTreeHost);
public:
    static std::unique_ptr<LayerTreeHost> create(WebPage&);

    explicit LayerTreeHost(WebPage&);
    ~LayerTreeHost();

    void willRenderFrame();
    void didRenderFrame();
#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
    void recoverFromContextLossHaiku();
#endif
#if USE(SUMMIT) && !USE(TEXTURE_MAPPER)
    void recoverFromContextLossSkia();
#endif

#if ENABLE(DAMAGE_TESTING)
    void notifyFrameDamageForTesting(WebCore::Region&&);
#endif

private:
    void updateRootLayer();
    WebCore::FloatRect visibleContentsRect() const;

    void requestCompositionForRenderingUpdate();

    // CoordinatedPlatformLayer::Client
    WebCore::CoordinatedTileManager& tileManager() const LIFETIME_BOUND override { return *m_tileManager; }
    Ref<WebCore::CoordinatedImageBackingStore> imageBackingStore(Ref<WebCore::NativeImage>&&) override;

    void attachLayer(WebCore::CoordinatedPlatformLayer&) override;
    void detachLayer(WebCore::CoordinatedPlatformLayer&) override;
    void notifyCompositionRequired() override;
    bool isCompositionRequiredOrOngoing() const override;
    void requestComposition(WebCore::CompositionReason) override;
    void didChangeLayerPendingScrollingPosition(WebCore::CoordinatedPlatformLayer&) override;
    void didApplyLayerScrollingPositions() override;
#if PLATFORM(HAIKU)
    std::optional<MonotonicTime> nextFrameTimeHaiku(MonotonicTime) const override;
    std::optional<std::pair<MonotonicTime, Seconds>> compositorFrameGridHaiku() const override;
#endif
    RunLoop* compositingRunLoop() const override;
    int maxTextureSize() const override;
    void willPaintTile() override;
    void didPaintTile() override;
#if USE(SKIA)
    void didPaintPreRenderedTile(WebCore::CoordinatedPlatformLayer&) override;
#endif

    // GraphicsLayerFactory
    Ref<WebCore::GraphicsLayer> createGraphicsLayer(WebCore::GraphicsLayer::Type, WebCore::GraphicsLayerClient&) override;

    // FrameRenderer
    uint64_t surfaceID() const override;
    void updateRenderingWithForcedRepaint() override;
    void scheduleRenderingUpdate() override;
    void scheduleRenderingUpdateRunLoopObserver() override;
    bool canUpdateRendering() const override;
    void updateRendering() override;
#if PLATFORM(HAIKU)
    bool updatesWhileFrozenHaiku() const override { return updatesBeforeShownHaiku(); }
    bool updatesBeforeShownHaiku() const;
#endif
    void suspend() override;
    void resume() override;
    void sizeDidChange() override;
    void backgroundColorDidChange() override;
    void releaseMemory(WTF::Critical) override;
    bool ensureDrawing() override;
    void fillGLInformation(RenderProcessInfo&&, CompletionHandler<void(RenderProcessInfo&&)>&&) override;
    WebCore::GraphicsLayerFactory* graphicsLayerFactory() override;
    void setRootCompositingLayer(WebCore::GraphicsLayer*) override;
    void setViewOverlayRootLayer(WebCore::GraphicsLayer*) override;
#if PLATFORM(WPE) && ENABLE(WPE_PLATFORM) && (USE(GBM) || OS(ANDROID))
    void preferredBufferFormatsDidChange() override;
#endif
#if ENABLE(DAMAGE_TESTING)
    void resetDamageHistoryForTesting() override;
    void foreachRegionInDamageHistoryForTesting(NOESCAPE const Function<void(const WebCore::Region&)>&) const override;
#endif
#if PLATFORM(GTK)
    void adjustTransientZoom(double, WebCore::FloatPoint, WebCore::FloatPoint) override;
    void commitTransientZoom(double, WebCore::FloatPoint, WebCore::FloatPoint) override;

    WebCore::FloatPoint constrainTransientZoomOrigin(double, WebCore::FloatPoint) const;
    WebCore::CoordinatedPlatformLayer* layerForTransientZoom() const;
    void applyTransientZoomToLayers(double, WebCore::FloatPoint);
#endif

    const WeakRef<WebPage> m_webPage;
    const Ref<CoordinatedSceneState> m_sceneState;
    WebCore::GraphicsLayer* m_rootCompositingLayer { nullptr };
    WebCore::GraphicsLayer* m_overlayCompositingLayer { nullptr };
    bool m_pendingResize { false };
    bool m_pendingForceRepaint { false };
    bool m_waitUntilPaintingFinished { false };
    bool m_isWaitingForRenderer { false };
    bool m_scheduledWhileWaitingForRenderer { false };
#if PLATFORM(HAIKU)
    void checkRenderingStallHaiku();
    void checkLivenessHaiku();
    MonotonicTime m_waitingForRendererSinceHaiku;
    std::optional<MonotonicTime> m_stallRecoveryStartedAtHaiku;
    RunLoop::Timer m_stallWatchdogHaiku;
    RunLoop::Timer m_livenessTimerHaiku;
    MonotonicTime m_lastRenderingUpdateHaiku;
    MonotonicTime m_lastScheduleRequestHaiku;
    bool m_reportedLivenessStallHaiku { false };
    bool m_renderingFrameStartedHaiku { false };
    std::optional<MonotonicTime> m_blockedInViewSinceHaiku;
    // SUMMIT_UPDATE_WAIT_TRACE=1: when the last rendering update started and
    // when an update was first asked for while the page waited for the
    // compositor.
    MonotonicTime m_updateStartedAtHaiku;
    MonotonicTime m_queuedWhileWaitingAtHaiku;
#if USE(TEXTURE_MAPPER)
    void releaseGraphicsWhileHiddenHaiku();
    void restoreGraphicsAfterHiddenHaiku();
    RunLoop::Timer m_hiddenGraphicsTimerHaiku;
    bool m_releasedGraphicsWhileHiddenHaiku { false };
    // For SUMMIT_HIDDEN_GPU_TRACE: when the page was shown, and whether its
    // graphics had to be restored, until its first frame.
    std::optional<MonotonicTime> m_shownAtHaiku;
    bool m_shownAfterReleaseHaiku { false };
#endif
#endif
    bool m_forceFrameSync { false };
    bool m_compositionRequired { false };
#if ENABLE(SCROLLING_THREAD)
    bool m_compositionRequiredInScrollingThread { false };
#endif
    const RefPtr<ThreadedCompositor> m_compositor;
    std::unique_ptr<WebCore::CoordinatedTileManager> m_tileManager;
    HashMap<uint64_t, Ref<WebCore::CoordinatedImageBackingStore>> m_imageBackingStores;
    uint64_t m_renderingUpdateID { 0 };

#if PLATFORM(GTK)
    bool m_transientZoom { false };
    double m_transientZoomScale { 1 };
    WebCore::FloatPoint m_transientZoomOrigin;
#endif

#if ENABLE(DAMAGE_TESTING)
    mutable Lock m_frameDamageHistoryForTestingLock;
    Vector<WebCore::Region> m_frameDamageHistoryForTesting WTF_GUARDED_BY_LOCK(m_frameDamageHistoryForTestingLock);
#endif
    std::shared_ptr<WebCore::Damage> m_damageInGlobalCoordinateSpace;
};

} // namespace WebKit

#endif // USE(COORDINATED_GRAPHICS)
