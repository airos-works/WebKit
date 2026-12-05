/*
 * Copyright (C) 2011-2025 Apple Inc. All rights reserved.
 * Copyright (C) 2011 Nokia Corporation and/or its subsidiary(-ies).
 * Copyright (C) 2012 Company 100, Inc.
 * Copyright (C) 2014-2019 Igalia S.L.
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

#include "config.h"
#include "LayerTreeHost.h"
#include <WebCore/LayerTreeAsTextOptions.h>

#if USE(COORDINATED_GRAPHICS)
#include "CoordinatedSceneState.h"
#include "DrawingArea.h"
#include "RenderProcessInfo.h"
#include "WebPageInlines.h"
#include "WebPageProxyMessages.h"
#include "WebProcess.h"
#include <WebCore/AsyncScrollingCoordinator.h>
#include <WebCore/Chrome.h>
#include <WebCore/CoordinatedTileManager.h>
#include <WebCore/Damage.h>
#include <WebCore/GraphicsLayerCoordinated.h>
#include <WebCore/LocalFrame.h>
#include <WebCore/LocalFrameView.h>
#include <WebCore/NativeImage.h>
#include <WebCore/PageOverlayController.h>
#include <WebCore/PlatformDisplay.h>
#include <WebCore/RenderLayerBacking.h>
#include <WebCore/RenderView.h>
#include <WebCore/ScrollingThread.h>
#include <WebCore/Settings.h>
#include <WebCore/ThreadedScrollingTree.h>
#include <WebCore/WindowEventLoop.h>
#include <wtf/Scope.h>
#include <wtf/SetForScope.h>
#include <wtf/MonotonicTime.h>
#include <wtf/SystemTracing.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/WallTime.h>
#include <wtf/glib/RunLoopSourcePriority.h>
#include <wtf/text/StringToIntegerConversion.h>
#if PLATFORM(HAIKU)
#include <cstdio>
#include <cstdlib>
#include <unistd.h>
#include <WebCore/RenderingStallHaiku.h>
#endif

#if PLATFORM(HAIKU)
namespace WebCore {
// Page.cpp: while set, Page::finalizeRenderingUpdate() completes the update
// without flushing the page's layers (nothing is painted or committed).
void summitSkipLayerFlushHaiku(bool);
// LargestContentfulPaintData.cpp: when the compositor finished a frame of
// the page (SUMMIT_LCP_PAINT_TIME=present).
class Page;
void summitFrameCompositedHaiku(const Page&, MonotonicTime);
}
#endif

namespace WebKit {
using namespace WebCore;

WTF_MAKE_TZONE_ALLOCATED_IMPL(LayerTreeHost);

static bool damageOverlayForcesPropagation()
{
    // WEBKIT_SHOW_DAMAGE draws the damage the layers report, so it needs propagation on even when the
    // propagateDamagingInformation setting that normally turns it on is off.
    const auto* showDamageEnvvar = getenv("WEBKIT_SHOW_DAMAGE");
    if (!showDamageEnvvar)
        return false;

    auto value = parseInteger<unsigned>(StringView::fromLatin1(showDamageEnvvar));
    return value && *value;
}

std::unique_ptr<LayerTreeHost> LayerTreeHost::create(WebPage& webPage)
{
    return makeUnique<LayerTreeHost>(webPage);
}

LayerTreeHost::LayerTreeHost(WebPage& webPage)
    : m_webPage(webPage)
    , m_sceneState(CoordinatedSceneState::create())
#if PLATFORM(HAIKU)
    , m_stallWatchdogHaiku(RunLoop::mainSingleton(), "LayerTreeHost::StallWatchdog"_s, this, &LayerTreeHost::checkRenderingStallHaiku)
    , m_livenessTimerHaiku(RunLoop::mainSingleton(), "LayerTreeHost::Liveness"_s, this, &LayerTreeHost::checkLivenessHaiku)
    , m_lastRenderingUpdateHaiku(MonotonicTime::now())
#if USE(TEXTURE_MAPPER)
    , m_hiddenGraphicsTimerHaiku(RunLoop::mainSingleton(), "LayerTreeHost::HiddenGraphics"_s, this, &LayerTreeHost::releaseGraphicsWhileHiddenHaiku)
#endif
#endif
{
#if PLATFORM(HAIKU)
    m_livenessTimerHaiku.startRepeating(1_s);
#endif
    {
        auto& rootLayer = m_sceneState->rootLayer();
        const auto& settings = webPage.corePage()->settings();
        const bool propagateDamage = settings.propagateDamagingInformation() || damageOverlayForcesPropagation();
        rootLayer.setDamagePropagationEnabled(propagateDamage);
        if (propagateDamage) {
            m_damageInGlobalCoordinateSpace = std::make_shared<Damage>(m_webPage->size());
            rootLayer.setDamageInGlobalCoordinateSpace(m_damageInGlobalCoordinateSpace);
        }

        Locker locker { rootLayer.lock() };
        rootLayer.setAnchorPoint(FloatPoint3D(0, 0, 0));
        rootLayer.setSize(m_webPage->size());
    }

    lazyInitialize(m_compositor, ThreadedCompositor::create(webPage, *this, m_sceneState.get()));
    m_tileManager = CoordinatedTileManager::create(m_compositor->threadSafeGrContext());

    std::optional<OptionSet<ThreadedCompositor::DamagePropagationFlags>> damagePropagationFlags;
    const auto& settings = webPage.corePage()->settings();
    if (settings.propagateDamagingInformation()) {
        damagePropagationFlags = OptionSet<ThreadedCompositor::DamagePropagationFlags> { };
        if (settings.unifyDamagedRegions())
            damagePropagationFlags->add(ThreadedCompositor::DamagePropagationFlags::Unified);
        if (settings.useDamagingInformationForCompositing())
            damagePropagationFlags->add(ThreadedCompositor::DamagePropagationFlags::UseForCompositing);
    }
    m_compositor->setDamagePropagationSettings(damagePropagationFlags, settings.damageRectangleThreshold());
}

LayerTreeHost::~LayerTreeHost()
{
    m_tileManager = nullptr;

    // ThreadedCompositor must be invalidated before invalidating CoordinatedSceneState
    // to invalidate pending layers in the compositor thread.
    m_compositor->invalidate();
    m_sceneState->invalidate();
}

uint64_t LayerTreeHost::surfaceID() const
{
    return m_compositor->surfaceID();
}

#if PLATFORM(HAIKU)
// A page being navigated away from or to keeps its layer tree frozen from the
// start of the provisional load until the new document is "visually
// non-empty" (WebPage::didStartPageTransition(), LocalFrameView::
// checkAndDispatchDidReachVisuallyNonEmptyState()), so that the old page stays
// on screen instead of a blank one. Frozen, the page had no rendering updates
// at all: no requestAnimationFrame callbacks, no IntersectionObserver or
// ResizeObserver deliveries, so no lazily loaded images started. A page that
// builds its first screen in animation frames, or whose first pictures load
// when an observer says they are in view, waited for whatever else made it
// count (a test page whose text is added in an animation frame while a web
// font loads: shown after 2.6 s, when the font failed, instead of 60 ms). In
// Chrome and Firefox those run before the first paint; only what reaches the
// screen waits. Here the update runs while the tree is frozen for the page
// transition alone, and commits nothing (no layer flush, no painting, no
// composition) until the page is shown. SUMMIT_UPDATE_BEFORE_SHOWN=0 turns
// this off.
bool LayerTreeHost::updatesBeforeShownHaiku() const
{
    static bool enabled = [] {
        const char* value = std::getenv("SUMMIT_UPDATE_BEFORE_SHOWN");
        return !value || strcmp(value, "0");
    }();
    if (!enabled || !m_layerTreeStateIsFrozen || m_isSuspended)
        return false;
    return m_webPage->layerTreeFreezeReasons() == OptionSet<WebPage::LayerTreeFreezeReason> { WebPage::LayerTreeFreezeReason::PageTransition };
}
#endif

void LayerTreeHost::scheduleRenderingUpdate()
{
    WTFEmitSignpost(this, LayerTreeHostScheduleRenderingUpdate, "isWaitingForRenderer %s", m_isWaitingForRenderer ? "yes" : "no");

#if PLATFORM(HAIKU)
    m_lastScheduleRequestHaiku = MonotonicTime::now();
    static bool traceLayerUpdates = [] {
        const char* value = std::getenv("SUMMIT_LAYER_UPDATE_TRACE");
        return value && value[0] == '1' && !value[1];
    }();
    if (traceLayerUpdates)
        std::fprintf(stderr, "Summit layer update: schedule waiting=%d queued=%d frozen=%d suspended=%d\n",
            m_isWaitingForRenderer, m_scheduledWhileWaitingForRenderer, m_layerTreeStateIsFrozen, m_isSuspended);
#endif

#if PLATFORM(HAIKU)
    if ((m_layerTreeStateIsFrozen && !updatesBeforeShownHaiku()) || m_isSuspended || m_webPage->size().isEmpty())
        return;
#else
    if (m_layerTreeStateIsFrozen || m_isSuspended || m_webPage->size().isEmpty())
        return;
#endif

    if (m_isWaitingForRenderer) {
#if PLATFORM(HAIKU)
        if (!m_scheduledWhileWaitingForRenderer && ThreadedCompositor::traceUpdateWaitHaiku())
            m_queuedWhileWaitingAtHaiku = MonotonicTime::now();
#endif
        m_scheduledWhileWaitingForRenderer = true;
#if PLATFORM(HAIKU)
        checkRenderingStallHaiku();
#endif
        return;
    }

    scheduleRenderingUpdateRunLoopObserver();
}

#if PLATFORM(HAIKU)
// A page that still runs but has waited seconds for the composition it asked
// for has stopped drawing (typing showed only after a tab switch). Asking for
// another update while one is pending does not come back here, so the first
// request that finds the page waiting starts a watchdog that checks every
// second until a composition arrives. The compositor first says why it is
// stuck and restarts itself; if the page is still waiting two seconds later,
// it stops waiting.
void LayerTreeHost::checkRenderingStallHaiku()
{
    if (!m_isWaitingForRenderer || m_isSuspended || m_layerTreeStateIsFrozen) {
        m_stallRecoveryStartedAtHaiku = std::nullopt;
        return;
    }
    auto now = MonotonicTime::now();
    Seconds waited = now - m_waitingForRendererSinceHaiku;
    if (waited < 2_s) {
        if (!m_stallWatchdogHaiku.isActive())
            m_stallWatchdogHaiku.startOneShot(2_s - waited);
        return;
    }
    if (!m_stallRecoveryStartedAtHaiku)
        m_stallRecoveryStartedAtHaiku = now;
    if (now - *m_stallRecoveryStartedAtHaiku < 2_s) {
        m_compositor->recoverFromStallHaiku(waited);
        m_stallWatchdogHaiku.startOneShot(1_s);
        return;
    }
    std::fprintf(stderr, "Summit layer tree stall: pid=%d no composition for %.1f s; updating the page without it\n",
        static_cast<int>(getpid()), waited.seconds());
    m_stallRecoveryStartedAtHaiku = std::nullopt;
    m_isWaitingForRenderer = false;
    m_scheduledWhileWaitingForRenderer = false;
    scheduleRenderingUpdateRunLoopObserver();
}

// Once a second: a page in view that something asked to draw but that has had
// no rendering update for two seconds has stalled somewhere between WebCore's
// refresh timer, this host's update observer and the compositor (typed text
// on GitHub showed only after a tab switch, and the stall report above never
// came: nothing reached it). Say what is pending at each step, once per
// stall, then restart each of them.
void LayerTreeHost::checkLivenessHaiku()
{
    Ref webPage = m_webPage;
    RefPtr corePage = webPage->corePage();
    if (!corePage || m_isUpdatingRendering || !webPage->isVisible()) {
        m_blockedInViewSinceHaiku = std::nullopt;
        return;
    }
    auto now = MonotonicTime::now();
    if (m_isSuspended || m_layerTreeStateIsFrozen) {
        // A page in view whose rendering stays suspended (or frozen longer
        // than a slow load would keep it) draws nothing. Only reported: the
        // drawing area keeps its own record of the suspension.
        if (!m_blockedInViewSinceHaiku)
            m_blockedInViewSinceHaiku = now;
        Seconds blocked = now - *m_blockedInViewSinceHaiku;
        // A page that a navigation to another site left in the back/forward
        // cache (WebPage::suspendForProcessSwap()) is frozen for good and
        // still thinks it is in view; it is not the one being shown.
        auto freezeReasons = webPage->layerTreeFreezeReasons();
        if (freezeReasons.contains(WebPage::LayerTreeFreezeReason::PageSuspended))
            return;
        if (blocked >= (m_isSuspended ? 2_s : 10_s) && !std::exchange(m_reportedLivenessStallHaiku, true)) {
            std::fprintf(stderr, "Summit page stall: pid=%d in view but rendering %s for %.1f s (freeze reasons %#x); WebCore scheduler: %s\n",
                static_cast<int>(getpid()), m_isSuspended ? "suspended" : "frozen", blocked.seconds(), freezeReasons.toRaw(),
                makeUTF8CString(describeRenderingUpdateSchedulerHaiku(*corePage)).legacyCStringPointer());
        }
        return;
    }
    m_blockedInViewSinceHaiku = std::nullopt;
    Seconds sinceUpdate = now - m_lastRenderingUpdateHaiku;
    if (sinceUpdate < 2_s)
        return;
    bool refreshPending = isRenderingUpdateSchedulerPendingHaiku(*corePage);
    bool requested = m_lastScheduleRequestHaiku > m_lastRenderingUpdateHaiku;
    bool observerScheduled = m_renderingUpdateRunLoopObserver->isScheduled();
    if (!refreshPending && !requested && !observerScheduled && !m_isWaitingForRenderer)
        return;
    if (!std::exchange(m_reportedLivenessStallHaiku, true)) {
        std::fprintf(stderr, "Summit page stall: pid=%d no rendering update for %.1f s; WebCore scheduler: %s; drawing asked for %s; update observer %s; waiting for the compositor %s\n",
            static_cast<int>(getpid()), sinceUpdate.seconds(), makeUTF8CString(describeRenderingUpdateSchedulerHaiku(*corePage)).legacyCStringPointer(),
            requested ? "since the last update" : "not since the last update", observerScheduled ? "pending" : "not pending",
            m_isWaitingForRenderer ? "yes" : "no");
    }
    if (m_isWaitingForRenderer) {
        checkRenderingStallHaiku();
        return;
    }
    if (refreshPending)
        restartRenderingUpdateSchedulerHaiku(*corePage);
    if (m_renderingUpdateRunLoopObserver->isScheduled())
        m_renderingUpdateRunLoopObserver->invalidate();
    scheduleRenderingUpdateRunLoopObserver();
}
#endif

void LayerTreeHost::scheduleRenderingUpdateRunLoopObserver()
{
    FrameRenderer::scheduleRenderingUpdateRunLoopObserver();

    // Avoid running any more tasks before the runloop observer fires.
    WindowEventLoop::breakToAllowRenderingUpdate();
}

bool LayerTreeHost::canUpdateRendering() const
{
    return !m_isWaitingForRenderer;
}

void LayerTreeHost::updateRendering()
{
#if PLATFORM(HAIKU)
    static bool traceRenderPhases = [] {
        const char* value = std::getenv("SUMMIT_RENDER_UPDATE_PHASE_TRACE");
        return value && value[0] == '1' && !value[1];
    }();
    auto phaseStart = traceRenderPhases ? MonotonicTime::now() : MonotonicTime { };
    auto afterPageUpdate = phaseStart;
    auto afterFinalize = phaseStart;
    auto afterSceneFlush = phaseStart;
    static bool traceLayerUpdates = [] {
        const char* value = std::getenv("SUMMIT_LAYER_UPDATE_TRACE");
        return value && value[0] == '1' && !value[1];
    }();
    if (traceLayerUpdates)
        std::fprintf(stderr, "Summit layer update: begin waiting=%d queued=%d\n",
            m_isWaitingForRenderer, m_scheduledWhileWaitingForRenderer);
    // SUMMIT_SCROLL_FRAME_TRACE=1: when each rendering update starts, next to
    // the compositor's frame flushes (ThreadedCompositor), in microseconds of
    // the monotonic clock.
    static bool traceFrames = [] {
        const char* value = std::getenv("SUMMIT_SCROLL_FRAME_TRACE");
        return value && value[0] == '1' && !value[1];
    }();
    if (traceFrames)
        std::fprintf(stderr, "Summit rendering update: at=%lld\n", static_cast<long long>(MonotonicTime::now().secondsSinceEpoch().microseconds()));
#endif
    invalidateRenderingUpdateRunLoopObserver();

    RELEASE_ASSERT(!m_isUpdatingRendering);
#if PLATFORM(HAIKU)
    bool beforeShown = false;
    if (m_layerTreeStateIsFrozen) {
        if (!updatesBeforeShownHaiku())
            return;
        beforeShown = true;
    }
#else
    if (m_layerTreeStateIsFrozen)
        return;
#endif
#if PLATFORM(HAIKU)
    m_lastRenderingUpdateHaiku = MonotonicTime::now();
    m_updateStartedAtHaiku = m_lastRenderingUpdateHaiku;
    m_reportedLivenessStallHaiku = false;
#endif

#if PLATFORM(HAIKU)
    // Runs after reentrancyProtector has been destroyed (declared before it).
    auto scheduleRequestedWhileUpdating = makeScopeExit([this] {
        if (!std::exchange(m_renderingUpdateRequestedWhileUpdatingHaiku, false))
            return;
        static bool traceLayerUpdates = [] {
            const char* value = std::getenv("SUMMIT_LAYER_UPDATE_TRACE");
            return value && value[0] == '1' && !value[1];
        }();
        if (traceLayerUpdates)
            std::fprintf(stderr, "Summit layer update: requested while updating\n");
        scheduleRenderingUpdate();
    });
#endif
    SetForScope<bool> reentrancyProtector(m_isUpdatingRendering, true);


    TraceScope traceScope(LayerTreeHostRenderingUpdateStart, LayerTreeHostRenderingUpdateEnd);

    m_renderingUpdateID++;

    m_tileManager->didStartRenderingUpdate(m_renderingUpdateID);

    Ref page = m_webPage;
    page->updateRendering();
#if PLATFORM(HAIKU)
    if (traceRenderPhases)
        afterPageUpdate = MonotonicTime::now();
    // Still frozen (an update during it may have shown the page, which then
    // goes on as any other): finish WebCore's update without its layer flush
    // and send nothing to the compositor.
    if (beforeShown && m_layerTreeStateIsFrozen) {
        static bool traceBeforeShown = [] {
            const char* value = std::getenv("SUMMIT_FIRST_SHOWN_TRACE");
            return value && value[0] == '1' && !value[1];
        }();
        if (traceBeforeShown)
            std::fprintf(stderr, "Summit first shown: pid=%d rendering update before the page is shown (%.1f ms)\n",
                static_cast<int>(getpid()), (MonotonicTime::now() - m_lastRenderingUpdateHaiku).milliseconds());
        page->flushPendingEditorStateUpdate();
        WebCore::summitSkipLayerFlushHaiku(true);
        page->finalizeRenderingUpdate({ });
        WebCore::summitSkipLayerFlushHaiku(false);
        page->didUpdateRendering({ });
        return;
    }
#endif
    page->flushPendingEditorStateUpdate();
#if PLATFORM(MAC) || PLATFORM(WPE) || PLATFORM(GTK)
    // ThemeColorChanged is declared for those ports only.
    page->flushPendingThemeColorChange();
#endif

    if (m_overlayCompositingLayer)
        m_overlayCompositingLayer->flushCompositingState(visibleContentsRect());

    OptionSet<FinalizeRenderingUpdateFlags> flags;
#if PLATFORM(GTK)
    if (!m_transientZoom)
        flags.add(FinalizeRenderingUpdateFlags::ApplyScrollingTreeLayerPositions);
#else
    flags.add(FinalizeRenderingUpdateFlags::ApplyScrollingTreeLayerPositions);
#endif
    page->finalizeRenderingUpdate(flags);
#if PLATFORM(HAIKU)
    if (traceRenderPhases)
        afterFinalize = MonotonicTime::now();
    // SUMMIT_LAYER_TREE_DUMP=1: the page's layer tree as text (positions,
    // sizes, what each layer draws, opacity, painting phases), whenever it
    // changed, at most once a second. Finds what the compositor is told to
    // draw when a page shows less than it should.
    static const bool dumpLayerTree = [] {
        const char* value = getenv("SUMMIT_LAYER_TREE_DUMP");
        return value && value[0] == '1' && !value[1];
    }();
    if (dumpLayerTree && m_rootCompositingLayer) {
        static MonotonicTime lastDump;
        static String lastTree;
        if (MonotonicTime::now() - lastDump > 1_s) {
            lastDump = MonotonicTime::now();
            auto tree = m_rootCompositingLayer->layerTreeAsText({ WebCore::LayerTreeAsTextOptions::Debug, WebCore::LayerTreeAsTextOptions::IncludeVisibleRects,
                WebCore::LayerTreeAsTextOptions::IncludePaintingPhases, WebCore::LayerTreeAsTextOptions::IncludeContentLayers,
                WebCore::LayerTreeAsTextOptions::IncludeClipping, WebCore::LayerTreeAsTextOptions::IncludeRootLayerProperties });
            if (tree != lastTree) {
                lastTree = tree;
                fprintf(stderr, "Summit layer tree (pid %d):\n%s\n", getpid(), makeUTF8CString(tree).legacyCStringPointer());
            }
        }
    }
#endif

    if (m_pendingResize)
        m_sceneState->setViewportSize(page->size(), page->deviceScaleFactor());

#if PLATFORM(GTK)
    // If we have an active transient zoom, we want the zoom to win over any changes
    // that WebCore makes to the relevant layers, so re-apply our changes after flushing.
    if (m_transientZoom)
        applyTransientZoomToLayers(m_transientZoomScale, m_transientZoomOrigin);
#endif

    if (RefPtr drawingArea = page->drawingArea())
        drawingArea->dispatchPendingCallbacksAfterEnsuringDrawing();

    bool didChangeSceneState = m_sceneState->flush(m_renderingUpdateID);
    m_tileManager->didFinishRenderingUpdate();
#if PLATFORM(HAIKU)
    if (traceRenderPhases)
        afterSceneFlush = MonotonicTime::now();
#endif
    if (m_compositionRequired || m_pendingResize || m_forceFrameSync || didChangeSceneState)
        requestCompositionForRenderingUpdate();

    m_compositionRequired = false;
    m_pendingResize = false;
    m_forceFrameSync = false;

    page->didUpdateRendering();

    // Eject any backing stores whose only reference is held in the HashMap cache.
    m_imageBackingStores.removeIf([](auto& it) {
        return it.value->hasOneRef();
    });

    if (m_waitUntilPaintingFinished) {
        m_sceneState->waitUntilPaintingFinished();
        m_waitUntilPaintingFinished = false;
    }
#if PLATFORM(HAIKU)
    if (traceRenderPhases) {
        auto finished = MonotonicTime::now();
        if (finished - phaseStart >= 2_ms)
            std::fprintf(stderr, "Summit render phases: wall=%.3f total=%.1f page=%.1f finalize=%.1f scene=%.1f finish=%.1f changed=%d\n",
                WallTime::now().secondsSinceEpoch().milliseconds(),
                (finished - phaseStart).milliseconds(), (afterPageUpdate - phaseStart).milliseconds(),
                (afterFinalize - afterPageUpdate).milliseconds(), (afterSceneFlush - afterFinalize).milliseconds(),
                (finished - afterSceneFlush).milliseconds(), didChangeSceneState);
    }
#endif
}

void LayerTreeHost::updateRootLayer()
{
    Vector<Ref<CoordinatedPlatformLayer>> children;
    if (m_rootCompositingLayer) {
        children.append(downcast<GraphicsLayerCoordinated>(m_rootCompositingLayer)->coordinatedPlatformLayer());
        if (m_overlayCompositingLayer)
            children.append(downcast<GraphicsLayerCoordinated>(m_overlayCompositingLayer)->coordinatedPlatformLayer());
    }

    m_sceneState->setRootLayerChildren(WTF::move(children));
}

void LayerTreeHost::setRootCompositingLayer(GraphicsLayer* graphicsLayer)
{
    if (m_rootCompositingLayer == graphicsLayer)
        return;

    m_rootCompositingLayer = graphicsLayer;
    updateRootLayer();
}

void LayerTreeHost::setViewOverlayRootLayer(GraphicsLayer* graphicsLayer)
{
    if (m_overlayCompositingLayer == graphicsLayer)
        return;

    m_overlayCompositingLayer = graphicsLayer;
    updateRootLayer();
}

void LayerTreeHost::updateRenderingWithForcedRepaint()
{
#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
    restoreGraphicsAfterHiddenHaiku();
#endif
    if (m_webPage->size().isEmpty()) {
        m_pendingForceRepaint = false;
        if (m_forcedRepaintAsyncCallback)
            m_forcedRepaintAsyncCallback();
        return;
    }

    if (m_isWaitingForRenderer) {
        if (m_forcedRepaintAsyncCallback)
            m_pendingForceRepaint = true;
        return;
    }

    m_pendingForceRepaint = false;
    protect(m_webPage)->corePage()->forceRepaintAllFrames();
    m_forceFrameSync = true;

    // Make sure `m_sceneState->waitUntilPaintingFinished()` is invoked at the
    // end of the currently running layer flush, or after the next one if there
    // is none ongoing at present.
    m_waitUntilPaintingFinished = true;

    // If updateRenderingWithForcedRepaint() is invoked via JS through e.g. a rAF() callback, a call
    // to `page->updateRendering()` _during_ a layer flush is responsible for that.
    // If m_isUpdatingRendering is true, that layer flush is still ongoing, so we do
    // not need to cancel pending ones and immediately flush again (re-entrancy!).
    if (m_isUpdatingRendering)
        return;
    updateRendering();
}

bool LayerTreeHost::ensureDrawing()
{
    if (m_layerTreeStateIsFrozen || m_isSuspended || m_webPage->size().isEmpty())
        return false;

    m_forceFrameSync = true;
    scheduleRenderingUpdate();
    return true;
}

void LayerTreeHost::sizeDidChange()
{
    m_pendingResize = true;
    if (m_isWaitingForRenderer)
        scheduleRenderingUpdate();
    else
        updateRendering();
}

#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
// A hidden page keeps its tiles, its swap chain's buffers and its compositor's
// GL context, and since Mesa's zink keeps what an idle process frees in its
// caches, hiding a tab gave back almost nothing: on the laptop's Radeon (whose
// 512 MiB of VRAM is full, so everything is in GTT, system memory) hidden tabs
// of ordinary sites held 85-250 MiB of GTT each, a blank page 68 MiB. After a
// page has been hidden for SUMMIT_HIDDEN_GPU_RELEASE_S seconds (30), the
// compositor drops its layers' tiles and targets, the textures composited
// pictures were uploaded to, its swap chain and its GL context, as after a
// lost context, and makes the driver let go of the memory
// (SUMMIT_HIDDEN_GPU_RELEASE=1 keeps the context). The page itself (DOM,
// script, decoded images, layers' contents buffers) stays. When it is shown,
// it is repainted and committed again; meanwhile the browser shows the frame
// it kept. SUMMIT_HIDDEN_GPU_RELEASE=0 turns it off.
static unsigned hiddenGraphicsReleaseLevelHaiku()
{
    static const unsigned level = [] {
        const char* value = getenv("SUMMIT_HIDDEN_GPU_RELEASE");
        if (!value)
            return 2u;
        return std::min(parseInteger<unsigned>(StringView::fromLatin1(value)).value_or(2u), 2u);
    }();
    return level;
}

static Seconds hiddenGraphicsReleaseDelayHaiku()
{
    static const Seconds delay = [] {
        const char* value = getenv("SUMMIT_HIDDEN_GPU_RELEASE_S");
        double seconds = value ? atof(value) : 30;
        return Seconds(std::max(seconds, 1.0));
    }();
    return delay;
}

static bool traceHiddenGraphicsHaiku()
{
    static const bool enabled = [] {
        const char* value = getenv("SUMMIT_HIDDEN_GPU_TRACE");
        return value && value[0] == '1' && !value[1];
    }();
    return enabled;
}

void LayerTreeHost::releaseGraphicsWhileHiddenHaiku()
{
    if (!m_isSuspended || m_releasedGraphicsWhileHiddenHaiku || !hiddenGraphicsReleaseLevelHaiku())
        return;
    // Not with a frame being rendered or a forced repaint outstanding, nor in
    // the back/forward cache: later. A rendering update that was waiting for
    // the compositor when the page was hidden (the compositor composes
    // nothing while hidden) is dropped, as after a lost context: the page is
    // repainted in full when shown.
    if (m_layerTreeStateIsFrozen || m_isUpdatingRendering || m_pendingForceRepaint || m_forcedRepaintAsyncCallback || m_renderingFrameStartedHaiku) {
        if (traceHiddenGraphicsHaiku())
            std::fprintf(stderr, "Summit hidden graphics: pid=%d not now (frozen %d updating %d forced %d frame %d)\n", static_cast<int>(getpid()),
                m_layerTreeStateIsFrozen, m_isUpdatingRendering, m_pendingForceRepaint || !!m_forcedRepaintAsyncCallback, m_renderingFrameStartedHaiku);
        m_hiddenGraphicsTimerHaiku.startOneShot(10_s);
        return;
    }
    auto images = WTF::map(m_imageBackingStores, [](auto& entry) {
        return entry.value.copyRef();
    });
    if (!m_compositor->releaseGraphicsWhileHiddenHaiku(hiddenGraphicsReleaseLevelHaiku() >= 2, WTF::move(images))) {
        m_hiddenGraphicsTimerHaiku.startOneShot(10_s);
        return;
    }
    // The layers' tiles go too (their buffers in this process), and every
    // layer is repainted and committed again in full when the page is shown.
    m_sceneState->resetBackingStoresAfterContextLossHaiku();
    m_releasedGraphicsWhileHiddenHaiku = true;
}

void LayerTreeHost::restoreGraphicsAfterHiddenHaiku()
{
    if (!std::exchange(m_releasedGraphicsWhileHiddenHaiku, false))
        return;
    invalidateRenderingUpdateRunLoopObserver();
    if (!m_compositor->restoreGraphicsAfterHiddenHaiku()) {
        // No context: as after a lost one, which tries again until one is made.
        recoverFromContextLossHaiku();
        return;
    }
    m_isWaitingForRenderer = false;
    m_scheduledWhileWaitingForRenderer = false;
    m_pendingResize = true;
    m_forceFrameSync = true;
    protect(m_webPage)->corePage()->forceRepaintAllFrames();
}
#endif

void LayerTreeHost::suspend()
{
    FrameRenderer::suspend();
    m_compositor->suspend();
#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
    m_shownAtHaiku = std::nullopt;
    if (hiddenGraphicsReleaseLevelHaiku())
        m_hiddenGraphicsTimerHaiku.startOneShot(hiddenGraphicsReleaseDelayHaiku());
#endif
}

void LayerTreeHost::resume()
{
#if PLATFORM(HAIKU)
    // Time spent hidden is not time spent waiting.
    m_waitingForRendererSinceHaiku = MonotonicTime::now();
    m_lastRenderingUpdateHaiku = m_waitingForRendererSinceHaiku;
    m_stallRecoveryStartedAtHaiku = std::nullopt;
#if USE(TEXTURE_MAPPER)
    m_hiddenGraphicsTimerHaiku.stop();
    m_shownAtHaiku = MonotonicTime::now();
    m_shownAfterReleaseHaiku = m_releasedGraphicsWhileHiddenHaiku;
    restoreGraphicsAfterHiddenHaiku();
#endif
#endif
    m_compositor->resume();
    FrameRenderer::resume();
}

GraphicsLayerFactory* LayerTreeHost::graphicsLayerFactory()
{
    return this;
}

FloatRect LayerTreeHost::visibleContentsRect() const
{
    Ref webPage = m_webPage;
    if (auto* localMainFrameView = webPage->localMainFrameView())
        return FloatRect({ }, localMainFrameView->sizeForVisibleContent(ScrollableArea::VisibleContentRectIncludesScrollbars::Yes));
    return webPage->bounds();
}

void LayerTreeHost::backgroundColorDidChange()
{
    m_compositor->backgroundColorDidChange();
}

void LayerTreeHost::attachLayer(CoordinatedPlatformLayer& layer)
{
    layer.setDamagePropagationEnabled(!!m_damageInGlobalCoordinateSpace);
    if (m_damageInGlobalCoordinateSpace)
        layer.setDamageInGlobalCoordinateSpace(m_damageInGlobalCoordinateSpace);

    m_sceneState->addLayer(layer);
}

void LayerTreeHost::detachLayer(CoordinatedPlatformLayer& layer)
{
    m_sceneState->removeLayer(layer);
}

void LayerTreeHost::notifyCompositionRequired()
{
#if ENABLE(SCROLLING_THREAD)
    if (ScrollingThread::isCurrentThread()) {
        m_compositionRequiredInScrollingThread = true;
        return;
    }
#endif
    m_compositionRequired = true;
}

bool LayerTreeHost::isCompositionRequiredOrOngoing() const
{
    return m_compositionRequired || m_forceFrameSync || m_compositor->isActive();
}

void LayerTreeHost::requestComposition(CompositionReason reason)
{
    m_compositor->requestComposition(reason);
}

void LayerTreeHost::didChangeLayerPendingScrollingPosition(CoordinatedPlatformLayer& layer)
{
    m_sceneState->didChangeLayerPendingScrollingPosition(layer);
}

void LayerTreeHost::didApplyLayerScrollingPositions()
{
    m_sceneState->commitPendingScrollingPositions();

#if ENABLE(SCROLLING_THREAD)
    if (ScrollingThread::isCurrentThread() && std::exchange(m_compositionRequiredInScrollingThread, false))
        requestComposition(CompositionReason::AsyncScrolling);
#endif
}

#if PLATFORM(HAIKU)
std::optional<MonotonicTime> LayerTreeHost::nextFrameTimeHaiku(MonotonicTime now) const
{
    return m_compositor->nextFrameTimeHaiku(now);
}

std::optional<std::pair<MonotonicTime, Seconds>> LayerTreeHost::compositorFrameGridHaiku() const
{
    return m_compositor->frameGridHaiku();
}
#endif

RunLoop* LayerTreeHost::compositingRunLoop() const
{
    return m_compositor->runLoop();
}

int LayerTreeHost::maxTextureSize() const
{
    return m_compositor->maxTextureSize();
}

void LayerTreeHost::willPaintTile()
{
    m_sceneState->willPaintTile();
}

void LayerTreeHost::didPaintTile()
{
    m_sceneState->didPaintTile();
    m_compositor->pendingTilesDidChange();
}

#if USE(SKIA)
void LayerTreeHost::didPaintPreRenderedTile(CoordinatedPlatformLayer& layer)
{
    if (m_sceneState->didPaintPreRenderedTile(layer) == CoordinatedSceneState::ChangedPreRenderedTiles::Yes)
        m_compositor->preRenderedTilesDidChange();
}
#endif

Ref<CoordinatedImageBackingStore> LayerTreeHost::imageBackingStore(Ref<NativeImage>&& nativeImage)
{
    auto nativeImageID = nativeImage->uniqueID();
    auto addResult = m_imageBackingStores.ensure(nativeImageID, [&] {
#if USE(TEXTURE_MAPPER)
        return CoordinatedImageBackingStore::create(WTF::move(nativeImage));
#else
        return CoordinatedImageBackingStore::create(WTF::move(nativeImage), m_compositor->threadSafeGrContext());
#endif
    });
    return addResult.iterator->value;
}

Ref<GraphicsLayer> LayerTreeHost::createGraphicsLayer(GraphicsLayer::Type layerType, GraphicsLayerClient& client)
{
    return adoptRef(*new GraphicsLayerCoordinated(layerType, client, CoordinatedPlatformLayer::create(*this)));
}

#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
void LayerTreeHost::recoverFromContextLossHaiku()
{
    ASSERT(RunLoop::isMain());
    invalidateRenderingUpdateRunLoopObserver();
    if (std::exchange(m_renderingFrameStartedHaiku, false)) {
        if (RefPtr drawingArea = protect(m_webPage)->drawingArea())
            drawingArea->didCompleteRenderingUpdateDisplay();
    }
    if (!m_compositor->recreateContextHaiku())
        return;
    m_sceneState->resetBackingStoresAfterContextLossHaiku();
    m_compositor->resumeAfterContextLossHaiku();
    m_isWaitingForRenderer = false;
    m_scheduledWhileWaitingForRenderer = false;
    m_stallRecoveryStartedAtHaiku = std::nullopt;
    m_pendingResize = true;
    m_forceFrameSync = true;
    protect(m_webPage)->corePage()->forceRepaintAllFrames();
    scheduleRenderingUpdate();
}
#endif

#if USE(SUMMIT) && !USE(TEXTURE_MAPPER)
// The compositor lost its GL context (ThreadedCompositor::contextLostSkia()). Its new one has a new Skia context,
// and what was recorded or uploaded for the old one is made again: the painting engine records tiles for the new
// one, image contents are uploaded again, and every layer is repainted and committed in full.
void LayerTreeHost::recoverFromContextLossSkia()
{
    ASSERT(RunLoop::isMain());
    if (!m_compositor->recreateContextSkia())
        return;
    m_tileManager->setThreadSafeGrContextSummit(m_compositor->threadSafeGrContext());
    m_imageBackingStores.clear();
    m_sceneState->resetBackingStoresAfterContextLossHaiku();
    m_compositor->resumeAfterContextLossSkia();
    m_isWaitingForRenderer = false;
    m_scheduledWhileWaitingForRenderer = false;
    m_pendingResize = true;
    m_forceFrameSync = true;
    protect(m_webPage)->corePage()->forceRepaintAllFrames();
    scheduleRenderingUpdate();
}
#endif

void LayerTreeHost::willRenderFrame()
{
#if PLATFORM(HAIKU)
    m_renderingFrameStartedHaiku = true;
#endif
    if (RefPtr drawingArea = protect(m_webPage)->drawingArea())
        drawingArea->willStartRenderingUpdateDisplay();
}

void LayerTreeHost::didRenderFrame()
{
#if PLATFORM(HAIKU)
    m_renderingFrameStartedHaiku = false;
    if (ThreadedCompositor::overlapsRenderingHaiku()) {
        if (RefPtr corePage = protect(m_webPage)->corePage())
            WebCore::summitFrameCompositedHaiku(*corePage, MonotonicTime::now());
    }
#if USE(TEXTURE_MAPPER)
    if (m_shownAtHaiku) {
        if (traceHiddenGraphicsHaiku())
            std::fprintf(stderr, "Summit hidden graphics: pid=%d first frame %.1f ms after shown (restored %d)\n",
                static_cast<int>(getpid()), (MonotonicTime::now() - *m_shownAtHaiku).milliseconds(), m_shownAfterReleaseHaiku);
        m_shownAtHaiku = std::nullopt;
    }
#endif
#endif
    Ref webPage = m_webPage;
    if (RefPtr drawingArea = webPage->drawingArea())
        drawingArea->didCompleteRenderingUpdateDisplay();
    if (auto fps = m_compositor->fps()) {
        if (RefPtr document = webPage->corePage()->localTopDocument())
            document->addConsoleMessage(MessageSource::Rendering, MessageLevel::Info, makeString("FPS: "_s, *fps));
    }
}

void LayerTreeHost::requestCompositionForRenderingUpdate()
{
#if PLATFORM(HAIKU)
    static bool traceLayerUpdates = [] {
        const char* value = std::getenv("SUMMIT_LAYER_UPDATE_TRACE");
        return value && value[0] == '1' && !value[1];
    }();
    if (traceLayerUpdates)
        std::fprintf(stderr, "Summit layer update: request-composite\n");
#endif
    m_isWaitingForRenderer = true;
#if PLATFORM(HAIKU)
    m_waitingForRendererSinceHaiku = MonotonicTime::now();
    m_stallRecoveryStartedAtHaiku = std::nullopt;
    m_compositor->setUpdateWaitsForFrameHaiku(m_pendingForceRepaint || !!m_forcedRepaintAsyncCallback);
#endif
    m_compositor->requestCompositionForRenderingUpdate(m_renderingUpdateID, [this] {
#if PLATFORM(HAIKU)
        if (traceLayerUpdates)
            std::fprintf(stderr, "Summit layer update: did-composite queued=%d\n", m_scheduledWhileWaitingForRenderer);
#endif
        WTFBeginSignpost(this, DidComposite);
#if PLATFORM(HAIKU)
        // When the frame is done. With SUMMIT_OVERLAP_RENDERING this comes
        // once the composition has taken the update, before its frame is
        // drawn, and didRenderFrame() says it instead.
        if (!ThreadedCompositor::overlapsRenderingHaiku()) {
            if (RefPtr corePage = protect(m_webPage)->corePage())
                WebCore::summitFrameCompositedHaiku(*corePage, MonotonicTime::now());
        }
        // SUMMIT_UPDATE_WAIT_TRACE=1: what this rendering update waited for,
        // in ms. update: the update until it asked for a composition; wait:
        // from then until now. Its parts: queue (the compositor's frame
        // timer, and tilesWait, the tiles it waited to be painted), pre (the
        // composition's setup), commit (taking the layers' state),
        // tileUpdates (uploading their tiles), paint, present (swap and the
        // hand-over of the frame), dispatch (the main thread's turn to hear
        // of it). early=1: let go after the commit (SUMMIT_OVERLAP_RENDERING),
        // so the steps after it are not part of the wait (-1). held: how
        // long a rendering update asked for meanwhile was kept waiting (-1 if
        // none was).
        if (ThreadedCompositor::traceUpdateWaitHaiku()) {
            auto now = MonotonicTime::now();
            auto times = m_compositor->takeUpdateCompositionTimesHaiku();
            auto ms = [](MonotonicTime from, MonotonicTime to) {
                return from && to ? (to - from).milliseconds() : -1.0;
            };
            std::fprintf(stderr, "Summit update wait: pid=%d early=%d at=%lld update=%.2f wait=%.2f held=%.2f queue=%.2f tilesWait=%.2f pendingTiles=%u commit=%.2f tileUpdates=%.2f pre=%.2f paint=%.2f present=%.2f dispatch=%.2f\n",
                static_cast<int>(getpid()), times.releasedAfterCommit, static_cast<long long>(times.requested.secondsSinceEpoch().microseconds()),
                ms(m_updateStartedAtHaiku, times.requested), ms(times.requested, now),
                m_scheduledWhileWaitingForRenderer ? ms(m_queuedWhileWaitingAtHaiku, now) : -1.0,
                ms(times.requested, times.started), times.tilesReady ? ms(times.requested, times.tilesReady) : 0.0,
                times.pendingTilesAtRequest, ms(times.flushStarted, times.tileUpdatesStarted),
                ms(times.tileUpdatesStarted, times.flushed), ms(times.started, times.flushStarted), ms(times.flushed, times.painted), ms(times.painted, times.presented),
                ms(times.releasedAfterCommit ? times.tileUpdatesStarted : times.presented, now));
        }
#endif

        if (!m_pendingForceRepaint && m_forcedRepaintAsyncCallback)
            m_forcedRepaintAsyncCallback();

        m_isWaitingForRenderer = false;
        bool scheduledWhileWaitingForRenderer = std::exchange(m_scheduledWhileWaitingForRenderer, false);
        if (m_pendingForceRepaint) {
            if (!m_layerTreeStateIsFrozen)
                updateRenderingWithForcedRepaint();
            else if (m_forcedRepaintAsyncCallback)
                m_forcedRepaintAsyncCallback();
        }
#if PLATFORM(HAIKU)
        else if (!m_isSuspended && (!m_layerTreeStateIsFrozen || updatesBeforeShownHaiku()) && scheduledWhileWaitingForRenderer)
            scheduleRenderingUpdateRunLoopObserver();
#else
        else if (!m_isSuspended && !m_layerTreeStateIsFrozen && scheduledWhileWaitingForRenderer)
            scheduleRenderingUpdateRunLoopObserver();
#endif

        WTFEndSignpost(this, DidComposite);
    });
    WTFEmitSignpost(this, RequestCompositionForRenderingUpdate);
}

#if PLATFORM(GTK)
FloatPoint LayerTreeHost::constrainTransientZoomOrigin(double scale, FloatPoint origin) const
{
    Ref webPage = m_webPage;
    auto* frameView = webPage->localMainFrameView();
    if (!frameView)
        return origin;

    FloatRect visibleContentRect = frameView->visibleContentRectIncludingScrollbars();

    FloatPoint constrainedOrigin = visibleContentRect.location();
    constrainedOrigin.moveBy(-origin);

    IntSize scaledTotalContentsSize = frameView->totalContentsSize();
    scaledTotalContentsSize.scale(scale * webPage->viewScaleFactor() / webPage->totalScaleFactor());

    // Scaling may have exposed the overhang area, so we need to constrain the final
    // layer position exactly like scrolling will once it's committed, to ensure that
    // scrolling doesn't make the view jump.
    constrainedOrigin = ScrollableArea::constrainScrollPositionForOverhang(roundedIntRect(visibleContentRect),
        scaledTotalContentsSize, roundedIntPoint(constrainedOrigin), frameView->scrollOrigin(),
        frameView->headerHeight(), frameView->footerHeight());
    constrainedOrigin.moveBy(-visibleContentRect.location());
    constrainedOrigin = -constrainedOrigin;

    return constrainedOrigin;
}

CoordinatedPlatformLayer* LayerTreeHost::layerForTransientZoom() const
{
    auto* frameView = protect(m_webPage)->localMainFrameView();
    if (!frameView)
        return nullptr;

    RenderLayerBacking* renderViewBacking = frameView->renderView()->layer()->backing();
    if (!renderViewBacking)
        return nullptr;

    auto* scaledLayer = renderViewBacking->contentsContainmentLayer();
    if (!scaledLayer)
        scaledLayer = renderViewBacking->graphicsLayer();
    ASSERT(scaledLayer);
    return &downcast<GraphicsLayerCoordinated>(*scaledLayer).coordinatedPlatformLayer();
}

void LayerTreeHost::applyTransientZoomToLayers(double scale, FloatPoint origin)
{
    // FIXME: Scrollbars should stay in-place and change height while zooming.
    FloatPoint constrainedOrigin = constrainTransientZoomOrigin(scale, origin);
    auto* zoomLayer = layerForTransientZoom();

    TransformationMatrix transform;
    transform.translate(constrainedOrigin.x(), constrainedOrigin.y());
    transform.scale(scale);

    Locker locker { zoomLayer->lock() };
    zoomLayer->setTransform(transform);
    zoomLayer->setAnchorPoint(FloatPoint3D());
    zoomLayer->setPosition(FloatPoint());
}

void LayerTreeHost::adjustTransientZoom(double scale, FloatPoint origin, FloatPoint)
{
    m_transientZoom = true;
    m_transientZoomScale = scale;
    m_transientZoomOrigin = origin;

    applyTransientZoomToLayers(m_transientZoomScale, m_transientZoomOrigin);

    if (m_isWaitingForRenderer)
        scheduleRenderingUpdate();
    else
        updateRendering();
}

void LayerTreeHost::commitTransientZoom(double scale, FloatPoint origin, FloatPoint unscrolledOrigin)
{
    if (m_transientZoomScale == scale) {
        // If the page scale is already the target scale, setPageScaleFactor() will short-circuit
        // and not apply the transform, so we can't depend on it to do so.
        TransformationMatrix finalTransform;
        finalTransform.scale(scale);

        auto* zoomLayer = layerForTransientZoom();
        Locker locker { zoomLayer->lock() };
        zoomLayer->setTransform(finalTransform);
    }

    m_transientZoom = false;
    m_transientZoomScale = 1;
    m_transientZoomOrigin = FloatPoint();

    Ref webPage = m_webPage;
    webPage->scalePage(scale / webPage->viewScaleFactor(), roundedIntPoint(-unscrolledOrigin));
}
#endif

#if PLATFORM(WPE) && ENABLE(WPE_PLATFORM) && (USE(GBM) || OS(ANDROID))
void LayerTreeHost::preferredBufferFormatsDidChange()
{
    m_compositor->preferredBufferFormatsDidChange();
}
#endif

#if ENABLE(DAMAGE_TESTING)
void LayerTreeHost::notifyFrameDamageForTesting(Region&& damageRegion)
{
    Locker locker { m_frameDamageHistoryForTestingLock };
    m_frameDamageHistoryForTesting.append(WTF::move(damageRegion));
}

void LayerTreeHost::resetDamageHistoryForTesting()
{
    {
        Locker locker { m_frameDamageHistoryForTestingLock };
        m_frameDamageHistoryForTesting.clear();
    }
    m_compositor->enableFrameDamageNotificationForTesting();
}

void LayerTreeHost::foreachRegionInDamageHistoryForTesting(NOESCAPE const Function<void(const Region&)>& callback) const
{
    Locker locker { m_frameDamageHistoryForTestingLock };
    for (const auto& region : m_frameDamageHistoryForTesting)
        callback(region);
}
#endif

void LayerTreeHost::fillGLInformation(RenderProcessInfo&& info, CompletionHandler<void(RenderProcessInfo&&)>&& completionHandler)
{
    info.paintingThreadsCount = CoordinatedTileManager::numberOfPaintingThreads();
    m_compositor->fillGLInformation(WTF::move(info), WTF::move(completionHandler));
}

void LayerTreeHost::releaseMemory(WTF::Critical critical)
{
#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
    // Short of memory: a hidden page gives its GPU memory back now.
    if (critical == WTF::Critical::Yes && m_isSuspended) {
        m_hiddenGraphicsTimerHaiku.stop();
        releaseGraphicsWhileHiddenHaiku();
    }
#endif
    PlatformDisplay::sharedDisplay().skiaReleaseUnusedResources(critical);
    m_compositor->releaseMemory(critical);
}

} // namespace WebKit

#endif // USE(COORDINATED_GRAPHICS)
