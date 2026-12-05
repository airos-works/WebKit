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

#include "config.h"
#include "ThreadedCompositor.h"

#if PLATFORM(HAIKU)
#include "ProcessDiagnosticsHaiku.h"
#include "StartupTraceHaiku.h"
#endif

#if USE(COORDINATED_GRAPHICS)
#include "AcceleratedSurface.h"
#include "CoordinatedSceneState.h"
#include "LayerTreeHost.h"
#include "RenderProcessInfo.h"
#include "WebPage.h"
#include "WebProcess.h"
#if PLATFORM(HAIKU)
#include <WebCore/CoordinatedBackingStore.h>
#include <WebCore/CoordinatedBackingStoreTile.h>
#endif
#include <WebCore/CoordinatedImageBackingStore.h>
#include <WebCore/CoordinatedPlatformLayerBuffer.h>
#include <WebCore/CoordinatedPlatformLayer.h>
#include <WebCore/Damage.h>
#include <WebCore/FontCache.h>
#include <WebCore/Page.h>
#include <WebCore/PlatformDisplay.h>
#include <WebCore/Settings.h>
#include <WebCore/SkiaCompositingLayer.h>
#include <WebCore/SkiaDamageRegion.h>
#include <WebCore/TransformationMatrix.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <skia/core/SkCanvas.h>
#include <skia/core/SkFont.h>
#include <skia/core/SkFontMgr.h>
#include <skia/core/SkPaint.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END
#include <wtf/SetForScope.h>
#include <wtf/SystemTracing.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/text/StringBuilder.h>
#include <wtf/text/StringToIntegerConversion.h>

#if PLATFORM(HAIKU)
#include <wtf/haiku/RunLoopHaiku.h>
#include <OS.h>
#include <cstdio>
#include <unistd.h>
#include <cstdlib>
#include <cstring>
#endif

#if USE(GLIB_EVENT_LOOP)
#include <wtf/glib/RunLoopSourcePriority.h>
#endif

#if USE(TEXTURE_MAPPER)
#include <WebCore/TextureMapperLayer.h>
#endif

#if USE(LIBEPOXY)
#include <epoxy/egl.h>
#include <epoxy/gl.h>
#else
#include <GLES2/gl2.h>
#endif

#if PLATFORM(HAIKU)
namespace WebCore {
unsigned summitTakeTileHolesHaiku(unsigned& textureless);
}
#endif

#if PLATFORM(HAIKU)
namespace WebCore {
unsigned takeCreatedPoolTexturesHaiku(); // BitmapTexturePool.cpp
unsigned takeTextureAllocationsHaiku(); // BitmapTexture.cpp
}
#endif

namespace WebKit {
using namespace WebCore;

WTF_MAKE_TZONE_ALLOCATED_IMPL(ThreadedCompositor);

#if PLATFORM(HAIKU)
static bool traceCompositorTiming()
{
    static bool enabled = [] {
        const char* value = std::getenv("SUMMIT_COMPOSITOR_TIMING_TRACE");
        return value && value[0] == '1' && !value[1];
    }();
    return enabled;
}
#endif

#if PLATFORM(HAIKU)
bool ThreadedCompositor::traceUpdateWaitHaiku()
{
    static bool enabled = [] {
        const char* value = std::getenv("SUMMIT_UPDATE_WAIT_TRACE");
        return value && value[0] == '1' && !value[1];
    }();
    return enabled;
}

// The page's next rendering update starts once this composition has taken
// the layers' state of the last one, instead of once it has also uploaded
// that update's tiles, drawn the frame and handed it on: the main thread
// waited for those, and the update it had been asked for started that much
// later (about 3 ms a frame of tile uploads on tile-heavy pages on the X399
// with deferred presents, up to 300 ms while tiles were still being painted
// on linear.app; 12-14 ms more where presents wait or read the frame back,
// as on the laptop: getartcraft.com's animation went from 30-35 to 59 frames
// a second there). From the commit on, the composition works only on what
// it has taken, under each layer's own lock, as compositions for scrolling
// always have alongside an update; no scene lock is held when the page is
// let go. The next update's composition waits for this one to complete, as
// before. Not when the update has a forced repaint waiting (it is answered
// once the frame is done). SUMMIT_OVERLAP_RENDERING=0 waits for the whole
// composition, as before.
bool ThreadedCompositor::overlapsRenderingHaiku()
{
    static bool enabled = [] {
        const char* value = std::getenv("SUMMIT_OVERLAP_RENDERING");
        return !value || value[0] != '0' || value[1];
    }();
    return enabled;
}

ThreadedCompositor::UpdateCompositionTimesHaiku ThreadedCompositor::takeUpdateCompositionTimesHaiku()
{
    Locker locker { m_state.lock };
    return std::exchange(m_updateTimesHaiku, { });
}
#endif

#if PLATFORM(HAIKU)
std::atomic<int> ThreadedCompositor::s_maxTextureSizeHaiku { 0 };

void ThreadedCompositor::noteMaxTextureSizeHaiku(int size)
{
    if (size > 0)
        s_maxTextureSizeHaiku.store(size);
}
#endif

Ref<ThreadedCompositor> ThreadedCompositor::create(WebPage& webPage, LayerTreeHost& layerTreeHost, CoordinatedSceneState& sceneState)
{
    return adoptRef(*new ThreadedCompositor(webPage, layerTreeHost, sceneState));
}

ThreadedCompositor::ThreadedCompositor(WebPage& webPage, LayerTreeHost& layerTreeHost, CoordinatedSceneState& sceneState)
#if PLATFORM(HAIKU)
    // Ahead of page scripts and loading, like the scrolling thread it serves.
    : m_workQueue(WorkQueue::create("org.webkit.ThreadedCompositor"_s, WorkQueue::QOS::UserInteractive))
#else
    : m_workQueue(WorkQueue::create("org.webkit.ThreadedCompositor"_s))
#endif
    , m_layerTreeHost(&layerTreeHost)
    , m_surface(AcceleratedSurface::create(webPage, [this] { frameComplete(); }, AcceleratedSurface::RenderingPurpose::Composited))
    , m_sceneState(&sceneState)
#if USE(TEXTURE_MAPPER)
    , m_flipY(!m_surface->shouldPaintMirrored())
#endif
#if PLATFORM(HAIKU)
    // As CoordinatedSceneState::setViewportSize() rounds it.
    , m_viewportSize(expandedIntSize(FloatSize(webPage.size()).scaled(webPage.deviceScaleFactor())))
#else
    , m_viewportSize(webPage.size().scaled(webPage.deviceScaleFactor()))
#endif
    , m_deviceScaleFactor(webPage.deviceScaleFactor())
    , m_renderTimer(m_workQueue->runLoop(), "ThreadedCompositor::RenderTimer"_s, this, &ThreadedCompositor::renderLayerTree)
{
    ASSERT(RunLoop::isMain());

#if PLATFORM(HAIKU)
    ProcessDiagnosticsHaiku::compositorCreated();
    unsigned framesPerSecond = webPage.corePage()->displayNominalFramesPerSecond().value_or(60);
    if (const char* value = getenv("SUMMIT_COMPOSITOR_MAX_FPS")) {
        if (auto override = parseInteger<unsigned>(StringView::fromLatin1(value)); override && (!*override || (*override >= 30 && *override <= 240)))
            framesPerSecond = *override;
    }
    if (framesPerSecond)
        m_minimumFrameInterval = 1_s / framesPerSecond;
    m_surface->setRenderTargetReleasedHandler([this] { renderTargetReleased(); });
    m_surface->setRedisplayHandlerHaiku([this] { requestComposition(CompositionReason::Animation); });
#endif

    lazyInitialize(m_didCompositeRunLoopObserver, makeUnique<RunLoopObserver>(RunLoopObserver::WellKnownOrder::GraphicsCommit, [this] {
        this->didCompositeRunLoopObserverFired();
    }));

    initializeFPSCounter();

#if !USE(TEXTURE_MAPPER)
    // The accumulated-damage overlay is drawn by the Skia compositor only.
    if (const auto* showDamageEnvvar = getenv("WEBKIT_SHOW_DAMAGE")) {
        if (auto value = parseInteger<unsigned>(StringView::fromLatin1(showDamageEnvvar)); value && *value)
            m_damage.showAccumulatedDamageOverlay = true;
    }
#endif

    m_surface->didCreateCompositingRunLoop(m_workQueue->runLoop());

#if PLATFORM(HAIKU)
    auto contextStart = MonotonicTime::now();
    // The page's creation used to wait for the GL context (13.5 ms on the ROCK
    // 5). The main thread needs only the maximum texture size from it (tile
    // sizes), which the spare process learns ahead (noteMaxTextureSizeHaiku):
    // then the context is made on the compositor's queue while the page's
    // first document is built, and every task that renders is queued after it.
    // SUMMIT_ASYNC_COMPOSITOR_CONTEXT=0 waits as before.
    static const bool asyncContextAllowed = [] {
        const char* value = getenv("SUMMIT_ASYNC_COMPOSITOR_CONTEXT");
        return !value || strcmp(value, "0");
    }();
    const int knownMaxTextureSize = asyncContextAllowed ? s_maxTextureSizeHaiku.load() : 0;
    if (knownMaxTextureSize)
        m_maxTextureSize = knownMaxTextureSize;
#endif
#if PLATFORM(HAIKU)
    const bool asyncContext = !!knownMaxTextureSize;
#else
    const bool asyncContext = false;
#endif
    auto createContext = [this, async = asyncContext] {
#if USE(GLIB_EVENT_LOOP)
        // Make sure rendering update is the highest priority task in worker loop.
        m_renderTimer.setPriority(RunLoopSourcePriority::RunLoopTimer - 1);
#endif

        // GLNativeWindowType depends on the EGL implementation: reinterpret_cast works
        // for pointers (only if they are 64-bit wide and not for other cases), and static_cast for
        // numeric types (and when needed they get extended to 64-bit) but not for pointers. Using
        // a plain C cast expression in this one instance works in all cases.
        static_assert(sizeof(GLNativeWindowType) <= sizeof(uint64_t), "GLNativeWindowType must not be longer than 64 bits.");
        auto nativeSurfaceHandle = (GLNativeWindowType)m_surface->window();
        auto context = GLContext::create(PlatformDisplay::sharedDisplay(), nativeSurfaceHandle);
        if (!context || !context->makeContextCurrent()) {
            Locker locker { m_state.lock };
            m_state.state = State::Invalidated;
            return;
        }

        // Made asynchronously, the size is already known and the main thread may be reading it.
        if (!async)
            glGetIntegerv(GL_MAX_TEXTURE_SIZE, &m_maxTextureSize);
#if PLATFORM(HAIKU)
        SUMMIT_STARTUP_TRACE("compositor GL context ready");
        ProcessDiagnosticsHaiku::setGLStrings(reinterpret_cast<const char*>(glGetString(GL_RENDERER)),
            reinterpret_cast<const char*>(glGetString(GL_VENDOR)), reinterpret_cast<const char*>(glGetString(GL_VERSION)));
#endif

#if USE(TEXTURE_MAPPER)
        m_context = WTF::move(context);
        m_textureMapper = TextureMapper::create();
#else
#if USE(SUMMIT)
        m_contextStateSkia = RefPtr { context->resourceState() };
#endif
        PlatformDisplay::sharedDisplay().setSkiaGLContextForCurrentThread(WTF::move(context));
        m_threadSafeGrContext = PlatformDisplay::sharedDisplay().skiaGrContext()->threadSafeProxy();
#endif
    };
#if PLATFORM(HAIKU)
    if (knownMaxTextureSize) {
        m_workQueue->dispatch([createContext = WTF::move(createContext), protectedThis = Ref { *this }, contextStart]() mutable {
            createContext();
            SUMMIT_NAV_TRACE("compositor GL context made in %.1f ms (the page did not wait)", (MonotonicTime::now() - contextStart).milliseconds());
        });
    } else {
        m_workQueue->dispatchSync(WTF::move(createContext));
        if (m_maxTextureSize > 0)
            noteMaxTextureSizeHaiku(m_maxTextureSize);
        // The page's creation waits for this (SUMMIT_NAV_TRACE=1).
        SUMMIT_NAV_TRACE("compositor GL context made in %.1f ms", (MonotonicTime::now() - contextStart).milliseconds());
    }
#else
    m_workQueue->dispatchSync(WTF::move(createContext));
#endif

#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
    // The two programs of every first frame, before it is asked for.
    if (!getenv("SUMMIT_WARM_SHADERS") || strcmp(getenv("SUMMIT_WARM_SHADERS"), "0")) {
        m_workQueue->dispatch([this, protectedThis = Ref { *this }] {
            warmShaderProgramsHaiku(2, false);
        });
    }
#endif

}

#if USE(SUMMIT) && !USE(TEXTURE_MAPPER)
// The compositor's GL context is lost when its share group is: a GPU reset loses every context of the process's
// group (an Adreno fault did, #310), and so does a canvas's raster context that fails (SkiaCanvasRasterQueue). Its
// frames then drew nothing and the page stayed as it was on screen. A lost context is found at the start of a
// frame, and everything made with it goes: the layers' targets, the swap chain's buffers, Skia's context, and on
// the main thread what was recorded or uploaded for it (LayerTreeHost::recoverFromContextLossSkia()), before the
// next frame is drawn with a new context in a new share group.
// SUMMIT_TEST_CONTEXT_LOSS_AFTER_FRAMES=N (a test): the compositor's share group is marked lost at its Nth frame.
bool ThreadedCompositor::checkContextLossSkia()
{
    ASSERT(m_workQueue->runLoop().isCurrent());
    if (!m_contextStateSkia)
        return false;
    static const unsigned loseAfterFrames = [] {
        const char* value = getenv("SUMMIT_TEST_CONTEXT_LOSS_AFTER_FRAMES");
        return value ? parseInteger<unsigned>(StringView::fromLatin1(value)).value_or(0) : 0;
    }();
    static std::atomic<unsigned> frames;
    if (loseAfterFrames && frames.fetch_add(1) + 1 == loseAfterFrames) {
        WTFLogAlways("Summit compositor: marking the compositor's GL context lost (SUMMIT_TEST_CONTEXT_LOSS_AFTER_FRAMES)");
        m_contextStateSkia->markLost();
    }
    if (m_contextStateSkia->isLost())
        return true;
    // A reset the driver reports (checkForContextLoss() marks the share group lost). The compositor's context is
    // the one current on this thread.
    auto* context = GLContext::current();
    return context && context->resourceState().sharesObjectsWith(*m_contextStateSkia) && context->checkForContextLoss();
}

void ThreadedCompositor::contextLostSkia()
{
    ASSERT(m_workQueue->runLoop().isCurrent());
    {
        Locker locker { m_state.lock };
        if (m_recoveringContextSkia || m_state.state == State::Invalidated)
            return;
        m_recoveringContextSkia = true;
        stopRenderTimer();
    }
    m_contextLostAtSkia = MonotonicTime::now();
    WTFLogAlways("Summit compositor: GL context lost; making a new one");
    RunLoop::mainSingleton().dispatch([this, protectedThis = Ref { *this }] {
        if (m_layerTreeHost)
            m_layerTreeHost->recoverFromContextLossSkia();
    });
}

bool ThreadedCompositor::recreateContextSkia()
{
    ASSERT(RunLoop::isMain());
    m_didCompositeRunLoopObserver->invalidate();
    bool ready = false;
    m_workQueue->dispatchSync([&] {
        {
            Locker locker { m_state.lock };
            if (m_state.state == State::Invalidated)
                return;
            stopRenderTimer();
        }
        // Once: what was made with the lost context. The UI process drops its views of the swap chain's buffers.
        if (m_contextStateSkia) {
            m_sceneState->invalidateCommittedLayers();
            m_surface->willDestroyGLContext();
            // Abandoned without GL calls (SkiaGLContext's destructor: the lost context cannot be made current).
            PlatformDisplay::sharedDisplay().setSkiaGLContextForCurrentThread(nullptr);
            m_contextStateSkia = nullptr;
            m_threadSafeGrContext = nullptr;
        }
        // In a new share group: PlatformDisplay::sharingGLContext() replaces a lost root.
        auto context = GLContext::create(PlatformDisplay::sharedDisplay(), (GLNativeWindowType)m_surface->window());
        if (!context || !context->makeContextCurrent())
            return;
        auto contextState = RefPtr { context->resourceState() };
        PlatformDisplay::sharedDisplay().setSkiaGLContextForCurrentThread(WTF::move(context));
        auto* grContext = PlatformDisplay::sharedDisplay().skiaGrContext();
        if (!grContext) {
            PlatformDisplay::sharedDisplay().setSkiaGLContextForCurrentThread(nullptr);
            return;
        }
        m_contextStateSkia = WTF::move(contextState);
        m_threadSafeGrContext = grContext->threadSafeProxy();
        Locker locker { m_state.lock };
        m_state.didCompositeRenderingUpdateFunction = nullptr;
        m_state.renderingUpdateID = std::nullopt;
        m_state.reasons = { };
        m_state.isWaitingForTiles = false;
        m_state.state = State::Idle;
        ready = true;
    });
    if (!ready) {
        // The driver may still be resetting: again in 200 ms.
        m_workQueue->dispatchAfter(200_ms, [this, protectedThis = Ref { *this }] {
            RunLoop::mainSingleton().dispatch([this, protectedThis = Ref { *this }] {
                if (m_layerTreeHost)
                    m_layerTreeHost->recoverFromContextLossSkia();
            });
        });
        return false;
    }
    WTFLogAlways("Summit compositor: new GL context %.1f ms after the loss was found", (MonotonicTime::now() - m_contextLostAtSkia).milliseconds());
    return true;
}

void ThreadedCompositor::resumeAfterContextLossSkia()
{
    ASSERT(RunLoop::isMain());
    Locker locker { m_state.lock };
    m_recoveringContextSkia = false;
    if (!m_state.reasons.isEmpty())
        scheduleUpdateLocked();
}
#endif

#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
// Shader programs the page is likely to need soon are compiled one per task
// (TextureMapper::warmShaderProgramsHaiku()): the two every first frame draws
// with while the page is fetched, the others once a frame has shown the
// page's tiles, each when no composition is waiting and none was sent for
// 100 ms, so neither the first frames nor a composition asked for meanwhile
// wait for them. On the Raspberry Pi 4, without a shader cache, the warm-up
// of all of them before the first frame put it 2.2 s later, and compiles
// right after a blank first frame held back the one with the page.
// SUMMIT_WARM_SHADERS=0 compiles each program when it is first drawn with.
// Fault injection affects only this process's compositor context. Retiring
// its share group exercises replacement of pooled textures and layer targets.
void ThreadedCompositor::testContextLossHaiku()
{
    static const unsigned afterFrames = [] {
        const char* value = getenv("SUMMIT_TEST_CONTEXT_LOSS_AFTER_FRAMES");
        return value ? parseInteger<unsigned>(StringView::fromLatin1(value)).value_or(0) : 0;
    }();
    static std::atomic<bool> injected { false };
    if (!afterFrames || m_renderCountHaiku < afterFrames || injected.exchange(true) || !m_context)
        return;
    m_context->resourceState().markLost();
    // Destroy through the owner so a recycled EGL handle cannot be destroyed
    // a second time when the recovery coordinator retires the old object.
    m_context = nullptr;
    WTFLogAlways("Summit GL test: destroyed compositor context=1 at=%.6f", MonotonicTime::now().secondsSinceEpoch().seconds());
}

void ThreadedCompositor::contextLostHaiku()
{
    ASSERT(m_workQueue->runLoop().isCurrent());
    {
        Locker locker { m_state.lock };
        if (m_recoveringContextHaiku || m_state.state == State::Invalidated)
            return;
        m_recoveringContextHaiku = true;
        stopRenderTimer();
    }
    m_contextRecoveryStartedHaiku = MonotonicTime::now();
    WTFLogAlways("Summit compositor: context lost at=%.6f; rebuilding retained scene", MonotonicTime::now().secondsSinceEpoch().seconds());
    RunLoop::mainSingleton().dispatch([this, protectedThis = Ref { *this }] {
        if (m_layerTreeHost)
            m_layerTreeHost->recoverFromContextLossHaiku();
    });
}

bool ThreadedCompositor::recreateContextHaiku()
{
    ASSERT(RunLoop::isMain());
    m_didCompositeRunLoopObserver->invalidate();
    bool ready = false;
    m_workQueue->dispatchSync([&] {
        {
            Locker locker { m_state.lock };
            if (m_state.state == State::Invalidated)
                return;
            stopRenderTimer();
        }
        m_sceneState->invalidateCommittedLayers();
        m_textureMapper = nullptr;
        m_surface->willDestroyGLContext();
        m_context = nullptr;
        auto context = GLContext::create(PlatformDisplay::sharedDisplay(), (GLNativeWindowType)m_surface->window());
        if (!context || !context->makeContextCurrent())
            return;
        m_context = WTF::move(context);
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &m_maxTextureSize);
        m_textureMapper = TextureMapper::create();
        m_shaderWarmupStartedHaiku = false;
        {
            Locker locker { m_state.lock };
            m_state.didCompositeRenderingUpdateFunction = nullptr;
            m_state.renderingUpdateID = std::nullopt;
            m_state.reasons = { };
            m_state.isWaitingForTiles = false;
            m_state.state = State::Idle;
            m_isWaitingForRenderTarget = false;
            m_releasedWhileHiddenHaiku = false;
        }
        ready = true;
    });
    if (!ready) {
        m_workQueue->dispatchAfter(200_ms, [this, protectedThis = Ref { *this }] {
            RunLoop::mainSingleton().dispatch([this, protectedThis = Ref { *this }] {
                if (m_layerTreeHost)
                    m_layerTreeHost->recoverFromContextLossHaiku();
            });
        });
    } else
        WTFLogAlways("Summit compositor: replacement ready at=%.6f", MonotonicTime::now().secondsSinceEpoch().seconds());
    return ready;
}

void ThreadedCompositor::resumeAfterContextLossHaiku()
{
    ASSERT(RunLoop::isMain());
    Locker locker { m_state.lock };
    m_recoveringContextHaiku = false;
}

// Mesa's zink keeps the GPU memory a process frees in caches of its screen:
// buffers go into one that destroys those unused for half a second only when
// another buffer goes in, and small allocations (tiles up to 1 MiB) live in
// 2 MiB slabs that go back only when an allocation of their size class
// reclaims them. A hidden page does neither, so what it freed stayed with
// the driver (a hidden tab held 85-250 MiB of GTT on the laptop). A few
// buffers made and deleted, once now and once after the cache's half second,
// make the driver let go of it. Called with a GL context current.
static void trimZinkCachesHaiku()
{
    // One size per slab allocator (256 B-4 KiB, 8-128 KiB, 256 KiB-1 MiB),
    // and one past the slabs, for the buffer cache.
    static constexpr GLsizeiptr sizes[] = { 256, 8 << 10, 256 << 10, 4 << 20 };
    static constexpr unsigned count = std::size(sizes);
    GLuint buffers[count];
    glGenBuffers(count, buffers);
    static const uint8_t bytes[256] = { };
    for (unsigned i = 0; i < count; ++i) {
        glBindBuffer(GL_ARRAY_BUFFER, buffers[i]);
        glBufferData(GL_ARRAY_BUFFER, sizes[i], nullptr, GL_STREAM_DRAW);
        // Some work for the GPU, so that the context submits and recycles
        // the batches that still hold what the page's last frames used.
        glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(bytes), bytes);
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glDeleteBuffers(count, buffers);
    glFinish();
}

void ThreadedCompositor::trimDriverCachesHaiku()
{
    ASSERT(m_workQueue->runLoop().isCurrent());
    {
        Locker locker { m_state.lock };
        if (!m_releasedWhileHiddenHaiku)
            return;
    }
    if (m_context) {
        if (m_context->makeContextCurrent())
            trimZinkCachesHaiku();
        return;
    }
    // Without a context of its own, on the main thread with the sharing
    // context, which BitmapTexturePool's timer makes current there too.
    RunLoop::mainSingleton().dispatch([] {
        auto context = PlatformDisplay::sharedDisplay().sharingGLContext();
        if (!context)
            return;
        GLContext::ScopedGLContextCurrent scopedCurrent(*context);
        trimZinkCachesHaiku();
    });
}

static bool traceHiddenGraphicsInCompositorHaiku()
{
    static const bool enabled = [] {
        const char* value = getenv("SUMMIT_HIDDEN_GPU_TRACE");
        return value && value[0] == '1' && !value[1];
    }();
    return enabled;
}

bool ThreadedCompositor::releaseGraphicsWhileHiddenHaiku(bool releaseContext, Vector<Ref<CoordinatedImageBackingStore>>&& images)
{
    ASSERT(RunLoop::isMain());
    bool released = false;
    m_workQueue->dispatchSync([&] {
        {
            Locker locker { m_state.lock };
            // A composition that only waits for the page to be shown is
            // dropped (restoreGraphicsAfterHiddenHaiku()); one in progress
            // is not.
            if ((m_state.state != State::Idle && m_state.state != State::Scheduled) || m_recoveringContextHaiku || m_releasedWhileHiddenHaiku) {
                if (traceHiddenGraphicsInCompositorHaiku())
                    std::fprintf(stderr, "Summit hidden graphics: pid=%d not now (compositor %s)\n", static_cast<int>(getpid()), stateToString(m_state.state).characters());
                return;
            }
        }
        if (!m_context || !m_context->makeContextCurrent())
            return;
        auto started = MonotonicTime::now();
        {
            Locker locker { m_state.lock };
            m_releasedWhileHiddenHaiku = true;
            m_recoveringContextHaiku = true;
            stopRenderTimer();
            m_state.didCompositeRenderingUpdateFunction = nullptr;
            m_state.renderingUpdateID = std::nullopt;
            m_state.reasons = { };
            m_state.isWaitingForTiles = false;
            m_state.state = State::Idle;
        }
        // The layers' tiles and targets (their textures go back to
        // BitmapTexturePool, whose timer deletes them: none was used for
        // longer than it keeps them), the swap chain's buffers, and with
        // releaseContext the context, its texture mapper and its programs.
        m_sceneState->releaseCommittedLayersWhileHiddenHaiku();
        // The textures pictures composited as layers were uploaded to.
        for (auto& image : images) {
            if (auto* buffer = image->buffer())
                buffer->releaseUploadedTextureHaiku();
        }
        m_surface->willDestroyGLContext();
        if (releaseContext) {
            m_textureMapper = nullptr;
            glFinish();
            m_context = nullptr;
            m_shaderWarmupStartedHaiku = false;
        } else
            glFinish();
        released = true;
        if (traceHiddenGraphicsInCompositorHaiku())
            std::fprintf(stderr, "Summit hidden graphics: pid=%d released (context %d) in %.1f ms\n", static_cast<int>(getpid()), releaseContext, (MonotonicTime::now() - started).milliseconds());
    });
    if (released) {
        // After the pool's timer has deleted the tiles' textures (500 ms),
        // and again once the driver's cache has kept them half a second.
        for (auto delay : { 1500_ms, 3000_ms }) {
            m_workQueue->dispatchAfter(delay, [this, protectedThis = Ref { *this }] {
                trimDriverCachesHaiku();
            });
        }
    }
    return released;
}

bool ThreadedCompositor::restoreGraphicsAfterHiddenHaiku()
{
    ASSERT(RunLoop::isMain());
    bool restored = false;
    m_workQueue->dispatchSync([&] {
        {
            Locker locker { m_state.lock };
            if (!m_releasedWhileHiddenHaiku || m_state.state == State::Invalidated)
                return;
        }
        auto started = MonotonicTime::now();
        if (!m_context) {
            auto context = GLContext::create(PlatformDisplay::sharedDisplay(), (GLNativeWindowType)m_surface->window());
            if (!context || !context->makeContextCurrent())
                return;
            m_context = WTF::move(context);
            glGetIntegerv(GL_MAX_TEXTURE_SIZE, &m_maxTextureSize);
            m_textureMapper = TextureMapper::create();
        } else if (!m_context->makeContextCurrent())
            return;
        {
            // Nothing composed while the page was hidden, and the main
            // thread repaints and commits everything now.
            Locker locker { m_state.lock };
            m_releasedWhileHiddenHaiku = false;
            m_recoveringContextHaiku = false;
            m_state.didCompositeRenderingUpdateFunction = nullptr;
            m_state.renderingUpdateID = std::nullopt;
            m_state.reasons = { };
            m_state.isWaitingForTiles = false;
            m_state.state = State::Idle;
            m_isWaitingForRenderTarget = false;
        }
        restored = true;
        if (traceHiddenGraphicsInCompositorHaiku())
            std::fprintf(stderr, "Summit hidden graphics: pid=%d compositor ready in %.1f ms\n", static_cast<int>(getpid()), (MonotonicTime::now() - started).milliseconds());
    });
    return restored;
}

void ThreadedCompositor::warmShaderProgramsHaiku(unsigned remaining, bool waitsForQuiet)
{
    ASSERT(m_workQueue->runLoop().isCurrent());
    if (!remaining || !m_context || !m_textureMapper)
        return;
    if (waitsForQuiet) {
        static constexpr Seconds quiet = 100_ms;
        Seconds wait;
        {
            Locker locker { m_state.lock };
            if (m_state.state == State::Invalidated)
                return;
            auto sinceFrame = MonotonicTime::now() - m_lastFrameSentHaiku;
            if (m_state.state != State::Idle || m_state.isRenderTimerActive)
                wait = quiet;
            else if (sinceFrame < quiet)
                wait = quiet - sinceFrame;
        }
        if (wait > 0_s) {
            m_workQueue->dispatchAfter(wait, [this, protectedThis = Ref { *this }, remaining] {
                warmShaderProgramsHaiku(remaining, true);
            });
            return;
        }
    }
    if (!m_context->makeContextCurrent())
        return;
    m_textureMapper->warmShaderProgramsHaiku();
    m_workQueue->dispatch([this, protectedThis = Ref { *this }, remaining, waitsForQuiet] {
        warmShaderProgramsHaiku(remaining - 1, waitsForQuiet);
    });
}
#endif

#if PLATFORM(HAIKU)
ThreadedCompositor::~ThreadedCompositor()
{
    ProcessDiagnosticsHaiku::compositorDestroyed();
}
#else
ThreadedCompositor::~ThreadedCompositor() = default;
#endif

uint64_t ThreadedCompositor::surfaceID() const
{
    ASSERT(RunLoop::isMain());
    return m_surface->surfaceID();
}

void ThreadedCompositor::invalidate()
{
    ASSERT(RunLoop::isMain());

    {
        Locker locker { m_state.lock };
        stopRenderTimer();
        m_state.didCompositeRenderingUpdateFunction = nullptr;
        m_state.state = State::Invalidated;
    }

    m_didCompositeRunLoopObserver->invalidate();
    m_workQueue->dispatchSync([this] {
#if USE(TEXTURE_MAPPER)
#if PLATFORM(HAIKU)
        bool canFlush = m_context && m_context->makeContextCurrent();
#else
        if (!m_context || !m_context->makeContextCurrent())
            return;
#endif
#endif

        // Update the scene at this point ensures the layers state are correctly propagated.
#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
        // Lost resources still need to be retired on the compositor queue.
        // Their retained context state suppresses GL deletion after loss.
        if (canFlush)
#endif
        m_sceneState->flushCompositingState(CompositionReason::RenderingUpdate, m_sceneState->takeRenderingUpdate());

        m_sceneState->invalidateCommittedLayers();
#if USE(TEXTURE_MAPPER)
        m_textureMapper = nullptr;
#endif
        m_surface->willDestroyGLContext();
#if USE(TEXTURE_MAPPER)
        m_context = nullptr;
#else
        PlatformDisplay::sharedDisplay().setSkiaGLContextForCurrentThread(nullptr);
#endif
    });
    m_sceneState = nullptr;
    m_layerTreeHost = nullptr;
    m_surface->willDestroyCompositingRunLoop();
    m_surface = nullptr;
}

#if PLATFORM(HAIKU)
// SUMMIT_SCROLL_FRAME_TRACE=1 prints when each frame's scene is taken and
// what the scrolling thread sampled for it (ThreadedScrollingTree).
static bool traceScrollFramesHaiku()
{
    static const bool enabled = [] {
        const char* value = getenv("SUMMIT_SCROLL_FRAME_TRACE");
        return value && !strcmp(value, "1");
    }();
    return enabled;
}

static bool framesKeepToGridHaiku()
{
    static const bool enabled = [] {
        const char* value = getenv("SUMMIT_FRAME_GRID");
        return !value || strcmp(value, "0");
    }();
    return enabled;
}

std::optional<MonotonicTime> ThreadedCompositor::nextFrameTimeHaiku(MonotonicTime now) const
{
    // SUMMIT_SCROLL_FRAME_TIMES=0: scroll animations are sampled when the
    // scrolling thread's refresh runs instead (ScrollingTreeCoordinated).
    static const bool sampleFrameTimes = [] {
        const char* value = getenv("SUMMIT_SCROLL_FRAME_TIMES");
        return !value || strcmp(value, "0");
    }();
    if (!sampleFrameTimes)
        return std::nullopt;
    double flushedDue = m_flushedFrameDueHaiku.load();
    Seconds interval { m_frameIntervalHaiku.load() };
    if (!flushedDue || !interval)
        return std::nullopt;
    auto next = MonotonicTime::fromRawSeconds(flushedDue) + interval;
    // A frame due more than a period ago is composed as soon as it is asked
    // for, and the grid starts again there (updateRenderTimer()).
    if (next < now - interval)
        return now;
    return next;
}

std::optional<std::pair<MonotonicTime, Seconds>> ThreadedCompositor::frameGridHaiku() const
{
    double flushedDue = m_flushedFrameDueHaiku.load();
    Seconds interval { m_frameIntervalHaiku.load() };
    if (!flushedDue || !interval)
        return std::nullopt;
    return std::make_pair(MonotonicTime::fromRawSeconds(flushedDue), interval);
}
#endif

void ThreadedCompositor::startRenderTimer()
{
    assertIsHeld(m_state.lock);
    ASSERT(!m_state.isRenderTimerActive);
    m_state.isRenderTimerActive = true;
    updateRenderTimer();
}

void ThreadedCompositor::stopRenderTimer()
{
    assertIsHeld(m_state.lock);
    m_state.isRenderTimerActive = false;
    updateRenderTimer();
}

void ThreadedCompositor::updateRenderTimer()
{
    assertIsHeld(m_state.lock);

    // m_renderTimer is bound to the compositor thread's run loop (m_workQueue), so it must be started
    // and stopped there. The render timer's desired state is tracked synchronously under m_state.lock by
    // m_state.isRenderTimerActive and may be changed from the main thread (e.g. from suspend()/resume()/
    // invalidate()), so hop to the compositor thread to bring the timer in line with that state.
    if (!m_workQueue->runLoop().isCurrent()) {
        m_workQueue->dispatch([protectedThis = Ref { *this }] {
            Locker locker { protectedThis->m_state.lock };
            protectedThis->updateRenderTimer();
        });
        return;
    }

    if (m_state.isRenderTimerActive) {
        if (!m_renderTimer.isActive()) {
            Seconds delay;
#if PLATFORM(HAIKU)
            if (testStallHaiku(TestStallHaiku::Timer))
                return;
            if (testStallHaiku(TestStallHaiku::Late)) {
                m_renderTimer.startOneShot(1_h);
                return;
            }
            // The next frame is due a period after the last one was due, not
            // after it started: started late by the timer's wake-up delay
            // (0.2 ms), each frame came that much later, and animations ran
            // at 59.2 frames a second on a 60 Hz screen, a frame repeated
            // every four seconds. Due more than a period ago (the compositor
            // was idle or behind), it is due now.
            // SUMMIT_FRAME_GRID=0 counts from when the last frame started.
            if (m_minimumFrameInterval && framesKeepToGridHaiku()) {
                auto now = MonotonicTime::now();
                auto due = m_frameDueHaiku + m_minimumFrameInterval;
                if (!m_frameDueHaiku || due < now - m_minimumFrameInterval)
                    due = now;
                delay = std::max(0_s, due - now);
                m_nextFrameDueHaiku = due;
            } else if (m_minimumFrameInterval && m_lastRenderTimestamp) {
                Seconds elapsed = MonotonicTime::now() - m_lastRenderTimestamp;
                if (elapsed < m_minimumFrameInterval)
                    delay = m_minimumFrameInterval - elapsed;
            }
#endif
            m_renderTimer.startOneShot(delay);
        }
    } else
        m_renderTimer.stop();
}

bool ThreadedCompositor::isOnlyRenderingUpdatePendingAndWaitingForTiles() const
{
    assertIsHeld(m_state.lock);
    return m_state.reasons.containsOnly({ CompositionReason::RenderingUpdate }) && m_state.isWaitingForTiles;
}

void ThreadedCompositor::suspend()
{
    ASSERT(RunLoop::isMain());
    m_surface->visibilityDidChange(false);

    if (++m_suspendedCount > 1)
        return;

    Locker locker { m_state.lock };
    stopRenderTimer();
}

void ThreadedCompositor::resume()
{
    ASSERT(RunLoop::isMain());
    m_surface->visibilityDidChange(true);

    ASSERT(m_suspendedCount > 0);
    if (--m_suspendedCount > 0)
        return;

    Locker locker { m_state.lock };
    if (m_state.state == State::Scheduled && !isOnlyRenderingUpdatePendingAndWaitingForTiles())
        startRenderTimer();
}

bool ThreadedCompositor::isActive() const
{
    Locker locker { m_state.lock };
    return m_state.state != State::Idle && m_state.state != State::Invalidated;
}

void ThreadedCompositor::backgroundColorDidChange()
{
    ASSERT(RunLoop::isMain());
    m_surface->backgroundColorDidChange();
}

#if PLATFORM(WPE) && ENABLE(WPE_PLATFORM) && (USE(GBM) || OS(ANDROID))
void ThreadedCompositor::preferredBufferFormatsDidChange()
{
    ASSERT(RunLoop::isMain());
    m_surface->preferredBufferFormatsDidChange();
}
#endif

void ThreadedCompositor::pendingTilesDidChange()
{
    Locker locker { m_state.lock };
    if (!m_state.isWaitingForTiles)
        return;

    if (m_sceneState->pendingTiles())
        return;

    m_state.isWaitingForTiles = false;
#if PLATFORM(HAIKU)
    if (traceUpdateWaitHaiku())
        m_updateTimesHaiku.tilesReady = MonotonicTime::now();
#endif
    scheduleUpdateLocked();
}

void ThreadedCompositor::preRenderedTilesDidChange()
{
#if USE(TEXTURE_MAPPER)
    // TextureMapper layers have no pre-rendered tiles (CoordinatedSceneState::didPaintPreRenderedTile()).
    ASSERT_NOT_REACHED();
#else
    m_workQueue->dispatch([this, protectedThis = Ref { *this }] {
        {
            Locker locker { m_state.lock };
            if (m_state.state == State::Invalidated)
                return;
        }

        // Keep processing pending tile updates for at most 2ms while no other composition is requested.
        auto deadline = MonotonicTime::now() + 2_ms;
        Function<bool()> shouldStopProcessingTiles = [&] -> bool {
            if (MonotonicTime::now() >= deadline)
                return true;

            Locker locker { m_state.lock };
            return m_state.isRenderTimerActive;
        };

        auto changedPreRenderedTiles = m_sceneState->processLayersWithPreRenderedTiles(shouldStopProcessingTiles);
        PlatformDisplay::sharedDisplay().skiaGrContext()->submit(GrSyncCpu::kNo);
        if (changedPreRenderedTiles == CoordinatedSceneState::ChangedPreRenderedTiles::Yes)
            preRenderedTilesDidChange();
    });
#endif
}

void ThreadedCompositor::setDamagePropagationSettings(std::optional<OptionSet<DamagePropagationFlags>> flags, unsigned rectangleThreshold)
{
    m_damage.flags = flags;

    rectangleThreshold = Damage::clampRectangleThreshold(rectangleThreshold);
    if (m_surface) {
        m_surface->setFrameDamageRectangleThreshold(rectangleThreshold);
        m_surface->setDamageUsedForCompositing(damageUsedForCompositing());
    }
}

bool ThreadedCompositor::damageUsedForCompositing() const
{
    // Only the Skia compositor draws just the damage rects. TextureMapper scissors with the damage
    // bounds, which needs neither fine-grained records nor swap-chain accumulation.
#if USE(TEXTURE_MAPPER)
    return false;
#else
    return m_damage.flags && m_damage.flags->contains(DamagePropagationFlags::UseForCompositing);
#endif
}

bool ThreadedCompositor::drawsOverlay() const
{
    // The damage overlay is drawn by paintToCurrentGLContext which draws over the damage itself.
    // Damaging what it drew would feed its own rects back into what they show next, growing
    // until they cover the surface. So the frame repaints in full instead.
    // The FPS counter has no such loop and damages its own box.
    // The TextureMapper compositor (air/OS) draws no overlay.
    return m_damage.showAccumulatedDamageOverlay;
}

#if ENABLE(DAMAGE_TESTING)
void ThreadedCompositor::enableFrameDamageNotificationForTesting()
{
    m_damage.shouldNotifyFrameDamageForTesting = true;
}
#endif

void ThreadedCompositor::recordFrameDamage(Damage&& damage)
{
#if ENABLE(DAMAGE_TESTING)
    if (m_damage.shouldNotifyFrameDamageForTesting && m_layerTreeHost)
        m_layerTreeHost->notifyFrameDamageForTesting(damage.regionForTesting());
#endif

    // Nothing changed this frame: an empty damage contributes nothing to the targets, since Damage::add()
    // ignores empty damage. Skip it rather than replace the recorded frame damage with an empty one.
    if (damage.isEmpty()) {
#if PLATFORM(HAIKU)
        // Unless there is none: a frame without recorded damage is read back
        // and drawn whole (AcceleratedSurface::didRenderFrame()), and one
        // whose only change was out of sight (a spinner scrolled away) had the
        // whole window read back and copied by app_server in every frame.
        if (!m_surface->frameDamage())
            m_surface->setFrameDamage(WTF::move(damage));
#endif
        return;
    }

    m_surface->setFrameDamage(WTF::move(damage));
}

#if !USE(TEXTURE_MAPPER)
static void drawDamageOverlay(SkCanvas& canvas, const Damage& damage, const IntSize& size, SkColor color)
{
    SkPaint paint;
    paint.setStyle(SkPaint::kFill_Style);
    paint.setColor(color);

    // Drawn as a region, so the translucent overlay composites once even where the rects touch. No region
    // means the damage covers the whole surface, which the overlay has to show as such.
    if (auto damageRegion = SkiaDamageRegion::create(damage, size))
        damageRegion->fillCanvasInDeviceSpace(canvas, paint);
    else
        canvas.drawPaint(paint);
}
#endif

#if USE(SUMMIT) && OS(ANDROID)
// SUMMIT_COMPOSITOR_TRACE=1: each composition on the compositor thread (stderr, logcat's WPEAndroid): why it ran, how
// long after the last frame was confirmed shown, and how long painting and handing the frame over took.
static bool traceCompositionsAndroid()
{
    static const bool enabled = [] {
        const char* value = std::getenv("SUMMIT_COMPOSITOR_TRACE");
        return value && value[0] == '1' && !value[1];
    }();
    return enabled;
}
static MonotonicTime s_lastFrameCompleteAndroid;
#endif

#if USE(TEXTURE_MAPPER)
void ThreadedCompositor::paintToTextureMapper(const OptionSet<CompositionReason>& reasons)
{
    const IntSize& size = m_viewportSize;
    TransformationMatrix matrix;
    matrix.scale(m_deviceScaleFactor);
#if PLATFORM(HAIKU)
    const bool tracePaint = traceCompositorTiming();
    const bigtime_t paintStartedAt = tracePaint ? system_time() : 0;
#endif
    FloatRect clipRect(FloatPoint { }, size);
    TextureMapperLayer& currentRootLayer = m_sceneState->rootLayer().ensureTarget();
    if (currentRootLayer.transform() != matrix)
        currentRootLayer.setTransform(matrix);

    bool sceneHasRunningAnimations = currentRootLayer.applyAnimationsRecursively(MonotonicTime::now());

#if PLATFORM(HAIKU)
    currentRootLayer.prepareContentsHaiku();
#endif
    m_textureMapper->beginPainting(m_flipY ? TextureMapper::FlipY::Yes : TextureMapper::FlipY::No);
    m_textureMapper->beginClip(TransformationMatrix(), FloatRoundedRect(clipRect));
#if PLATFORM(HAIKU)
    const bigtime_t clipStartedAt = tracePaint ? system_time() : 0;
#endif

#if PLATFORM(HAIKU)
    bool targetIsCurrentHaiku = false;
#endif
    std::optional<FloatRoundedRect> rectContainingRegionThatActuallyChanged;
#if PLATFORM(HAIKU)
    m_surface->setDamageCollectedHaiku(!!m_damage.flags);
#endif
    currentRootLayer.prepareForPainting(*m_textureMapper);
    if (m_damage.flags) {
        Damage frameDamage(size, m_damage.flags->contains(DamagePropagationFlags::Unified) ? Damage::Mode::BoundingBox : Damage::Mode::Rectangles);

        WTFBeginSignpost(this, CollectDamage);
        currentRootLayer.collectDamage(*m_textureMapper, frameDamage);
        WTFEndSignpost(this, CollectDamage);
#if PLATFORM(HAIKU)
        if (CoordinatedBackingStore::takeShowsLateUploadHaiku())
            frameDamage = Damage(size, Damage::Mode::Full);
        // What changed, for what TextureMapperLayer keeps across compositions
        // (the backdrop cache).
        TextureMapperLayer::noteFrameDamageHaiku(&frameDamage);
#endif

#if PLATFORM(HAIKU)
        // SUMMIT_DAMAGE_TRACE=1: each composition's damage, and the target's
        // (what changed since it was last current) that its clip is made of.
        static const bool traceDamage = [] {
            const char* value = getenv("SUMMIT_DAMAGE_TRACE");
            return value && !strcmp(value, "1");
        }();
        if (traceDamage) {
            StringBuilder rects;
            for (const auto& rect : frameDamage.rects())
                rects.append(' ', rect.x(), ',', rect.y(), ' ', rect.width(), 'x', rect.height());
            std::fprintf(stderr, "Summit damage trace: pid=%d at=%lld mode=%d frame%s\n", static_cast<int>(getpid()),
                static_cast<long long>(system_time()), static_cast<int>(frameDamage.mode()), makeUTF8CString(rects.toString()).legacyCStringPointer());
        }
#endif
        recordFrameDamage(WTF::move(frameDamage));

        if (m_damage.flags->contains(DamagePropagationFlags::UseForCompositing)) {
            if (drawsOverlay()) {
                // No damage means repaint the whole frame, so skip the scissor below too.
                m_textureMapper->setDamage(std::nullopt);
            } else {
                const auto& damageSinceLastSurfaceUse = m_surface->renderTargetDamage();
#if PLATFORM(HAIKU)
                // Nothing changed since this target was last current, so it
                // shows this frame already: a composition that only hands the
                // frame on (a page's last frame through app_server,
                // AcceleratedSurface::didRenderFrame) has nothing to draw. The
                // empty clip below would not stop it: TextureMapper::beginClip
                // takes an empty rectangle to the stencil, and every layer was
                // drawn against that (1.8 Mpx, about 20 ms of the Cubie A7S's
                // GPU, a quarter of a second after each blink of a caret).
                targetIsCurrentHaiku = damageSinceLastSurfaceUse && damageSinceLastSurfaceUse->isEmpty();
#endif
                if (damageSinceLastSurfaceUse && !FloatRect(damageSinceLastSurfaceUse->bounds()).contains(clipRect))
                    rectContainingRegionThatActuallyChanged = FloatRoundedRect(damageSinceLastSurfaceUse->bounds());
#if PLATFORM(HAIKU)
                if (traceDamage) {
                    StringBuilder rects;
                    if (damageSinceLastSurfaceUse) {
                        for (const auto& rect : damageSinceLastSurfaceUse->rects())
                            rects.append(' ', rect.x(), ',', rect.y(), ' ', rect.width(), 'x', rect.height());
                    } else
                        rects.append(" none (all)"_s);
                    std::fprintf(stderr, "Summit damage trace: pid=%d target%s\n", static_cast<int>(getpid()), makeUTF8CString(rects.toString()).legacyCStringPointer());
                }
#endif

                m_textureMapper->setDamage(damageSinceLastSurfaceUse);
            }
        }
    }

#if PLATFORM(HAIKU)
    if (targetIsCurrentHaiku)
        rectContainingRegionThatActuallyChanged = std::nullopt;
#endif
    if (rectContainingRegionThatActuallyChanged)
        m_textureMapper->beginClip(TransformationMatrix(), *rectContainingRegionThatActuallyChanged);

#if PLATFORM(HAIKU)
    const bigtime_t clearedAt = tracePaint ? system_time() : 0;
    if (!targetIsCurrentHaiku)
#endif
    m_surface->clear(reasons);
#if PLATFORM(HAIKU)
    const bigtime_t layerPaintStartedAt = tracePaint ? system_time() : 0;
#endif

    WTFBeginSignpost(this, PaintTextureMapperLayerTree);
#if PLATFORM(HAIKU)
    if (!targetIsCurrentHaiku)
#endif
    currentRootLayer.paint(*m_textureMapper);
    WTFEndSignpost(this, PaintTextureMapperLayerTree);
#if PLATFORM(HAIKU)
    const bigtime_t layerPaintedAt = tracePaint ? system_time() : 0;
#endif

    if (rectContainingRegionThatActuallyChanged)
        m_textureMapper->endClip();

    m_textureMapper->endClip();
    m_textureMapper->endPainting();
#if PLATFORM(HAIKU)
    if (tracePaint) {
        const bigtime_t finishedAt = system_time();
        // SUMMIT_PAINT_TRACE_MS: from how long a paint is reported (30).
        static const bigtime_t reportFrom = [] {
            const char* value = getenv("SUMMIT_PAINT_TRACE_MS");
            return static_cast<bigtime_t>((value && *value ? std::max(0.0, std::atof(value)) : 30.0) * 1000);
        }();
        if (finishedAt - paintStartedAt >= reportFrom)
            std::fprintf(stderr, "Summit compositor paint: total=%.1f setup=%.1f damage=%.1f clear=%.1f layers=%.1f finish=%.1f\n",
                (finishedAt - paintStartedAt) / 1000.0, (clipStartedAt - paintStartedAt) / 1000.0,
                (clearedAt - clipStartedAt) / 1000.0, (layerPaintStartedAt - clearedAt) / 1000.0,
                (layerPaintedAt - layerPaintStartedAt) / 1000.0, (finishedAt - layerPaintedAt) / 1000.0);
    }
#endif

    if (sceneHasRunningAnimations)
        requestComposition(CompositionReason::Animation);
}
#endif

TargetContents ThreadedCompositor::paintToCurrentGLContext(const OptionSet<CompositionReason>& reasons)
{
#if USE(TEXTURE_MAPPER)
    paintToTextureMapper(reasons);
    return TargetContents::Valid;
#else
    auto* canvas = m_surface->canvas();
    if (!canvas)
        return TargetContents::Invalid;

    TransformationMatrix viewportTransform;
    viewportTransform.scale(m_deviceScaleFactor);

    auto& rootLayer = m_sceneState->rootLayer().ensureTarget();
    rootLayer.setTransform(viewportTransform);

    // paint() collects this frame's damage into frameDamage, and limits the draw to what this target must
    // redraw: priorTargetDamage - what changed since the target was last current, read before this frame
    // is recorded - folded with frameDamage. An unset priorTargetDamage repaints the whole target.
    std::optional<Damage> frameDamage;
    std::optional<Damage> priorTargetDamage;
    const std::optional<SkColor> clearColor = m_surface->skiaClearColor(reasons);

    // Also collect for the accumulated-damage overlay, so it works with the compositing feature off.
    if (m_damage.flags || m_damage.showAccumulatedDamageOverlay)
        frameDamage = Damage(m_viewportSize, m_damage.flags && m_damage.flags->contains(DamagePropagationFlags::Unified) ? Damage::Mode::BoundingBox : Damage::Mode::Rectangles);

    // No layer damages the counter's box, so seed it here, before paint() collects.
    if (frameDamage && m_fpsCounter.drawsFPS)
        frameDamage->add(takeFPSCounterDamage());

    // Read the target's record before this frame is recorded into it.
    if (damageUsedForCompositing() && !drawsOverlay())
        priorTargetDamage = m_surface->renderTargetDamage();

#if USE(SUMMIT) && OS(ANDROID)
    const auto layersStartAndroid = traceCompositionsAndroid() ? MonotonicTime::now() : MonotonicTime { };
#endif
    canvas->save();
    const bool hasRunningAnimations = rootLayer.paint(*canvas, frameDamage, priorTargetDamage, clearColor);
    canvas->restore();
#if USE(SUMMIT) && OS(ANDROID)
    const auto layersEndAndroid = traceCompositionsAndroid() ? MonotonicTime::now() : MonotonicTime { };
#endif
#if USE(SUMMIT)
    m_frameChangedNothingSummit = frameDamage && frameDamage->isEmpty() && !m_damage.showAccumulatedDamageOverlay
        && !drawsOverlay() && !m_fpsCounter.drawsFPS;
#endif

    // Record into every target, so each one repaints this frame's damage the next time it is used.
    if (frameDamage)
        recordFrameDamage(WTF::move(*frameDamage));

    if (m_damage.showAccumulatedDamageOverlay) {
        if (const auto& damage = m_surface->renderTargetDamage(); damage && !damage->isEmpty()) {
            drawDamageOverlay(*canvas, *damage, m_viewportSize, SkColorSetARGB(128, 0, 255, 0));

            // Schedule one more composition, so that once damage stops the next frame repaints the
            // overlay away instead of leaving it frozen on an idle page.
            requestComposition(CompositionReason::Animation);
        }
    }

    // An overlay is redrawn every frame and is in no layer's damage, so tell the platform the whole
    // surface changed. Otherwise it may leave the previous frame's overlay on screen.
    if (drawsOverlay())
        m_surface->setFrameDamageForPlatformOnly(Damage(m_viewportSize, Damage::Mode::Full));

    if (m_fpsCounter.drawsFPS)
        drawFPSCounter(*canvas);

    if (auto* surface = canvas->getSurface())
        PlatformDisplay::sharedDisplay().skiaGrContext()->flushAndSubmit(surface, GrSyncCpu::kNo);
#if USE(SUMMIT) && OS(ANDROID)
    if (traceCompositionsAndroid()) {
        auto now = MonotonicTime::now();
        std::fprintf(stderr, "Summit composition paint: layers=%.2f flush=%.2f damage=%s\n", (layersEndAndroid - layersStartAndroid).milliseconds(),
            (now - layersEndAndroid).milliseconds(), frameDamage ? (frameDamage->isEmpty() ? "empty" : "some") : "none");
    }
#endif

    if (hasRunningAnimations)
        requestComposition(CompositionReason::Animation);

    return TargetContents::Valid;
#endif
}

#if HAVE(OS_SIGNPOST) || USE(SYSPROF_CAPTURE) || USE(ATRACE_CAPTURE)
static String reasonsToString(const OptionSet<CompositionReason>& reasons)
{
    StringBuilder builder;
    for (auto reason : reasons) {
        if (!builder.isEmpty())
            builder.append(", "_s);
        builder.append(enumName(reason));
    }
    return builder.toString();
}
#endif

void ThreadedCompositor::renderLayerTree()
{
    ASSERT(m_sceneState);
    ASSERT(m_workQueue->runLoop().isCurrent());
#if PLATFORM(GTK) || PLATFORM(WPE)
    TraceScope traceScope(RenderLayerTreeStart, RenderLayerTreeEnd);
#endif

    if (m_suspendedCount > 0)
        return;
#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
    {
        Locker locker { m_state.lock };
        if (m_recoveringContextHaiku)
            return;
    }
#endif
#if USE(SUMMIT) && !USE(TEXTURE_MAPPER)
    {
        Locker locker { m_state.lock };
        if (m_recoveringContextSkia)
            return;
    }
#endif

#if PLATFORM(HAIKU)
    // Every buffer of the swap chain is still with the UI process: the view
    // shows one and the rest are on their way back. Painting now would make the
    // chain allocate another full-size buffer (27 MB at 200%), and keep it,
    // since spare buffers are freed only once the page is hidden. Keep the
    // request and wait; renderTargetReleased() runs it as soon as one returns.
    // A buffer that never comes back must not freeze the page, so after a
    // while it paints anyway and the chain grows by one.
    // SUMMIT_SWAPCHAIN_WAIT=0 paints into a new buffer at once instead.
    static const bool waitForRenderTarget = [] {
        const char* value = getenv("SUMMIT_SWAPCHAIN_WAIT");
        return !value || strcmp(value, "0");
    }();
    if (waitForRenderTarget) {
        static constexpr Seconds waitLimit = 2_s;
        // The size of the last frame: a rendering update that changes it needs a new buffer anyway.
        IntSize size = m_viewportSize;
        Locker locker { m_state.lock };
        // Only a live, scheduled composition waits; the checks below end the others.
        bool live = m_state.state != State::Invalidated && m_state.isRenderTimerActive;
        if (live && !size.isEmpty() && !m_surface->hasRenderTargetFor(size)) {
            auto now = MonotonicTime::now();
            if (!m_isWaitingForRenderTarget) {
                m_isWaitingForRenderTarget = true;
                m_renderTargetWaitStartedAt = now;
            }
            Seconds waited = now - m_renderTargetWaitStartedAt;
            if (waited < waitLimit) {
                m_renderTimer.startOneShot(waitLimit - waited);
                return;
            }
            WTFLogAlways("Summit compositor: no buffer came back for %.1f s; painting into a new one", waited.seconds());
        }
        m_isWaitingForRenderTarget = false;
    }
#endif

    OptionSet<CompositionReason> reasons;
    std::optional<uint64_t> renderingUpdateID;
    bool shouldNotifiyDidComposite = false;
    {
        Locker locker { m_state.lock };

        if (m_state.state == State::Invalidated)
            return;

        // The timer has been stopped.
        if (!m_state.isRenderTimerActive)
            return;

        m_state.isRenderTimerActive = false;
        reasons = std::exchange(m_state.reasons, { });
        if (reasons.contains(CompositionReason::RenderingUpdate)) {
            if (m_state.isWaitingForTiles) {
                reasons.remove(CompositionReason::RenderingUpdate);
                m_state.reasons.add(CompositionReason::RenderingUpdate);
            } else {
                shouldNotifiyDidComposite = !!m_state.didCompositeRenderingUpdateFunction;
                renderingUpdateID = std::exchange(m_state.renderingUpdateID, std::nullopt);
            }
        }

        ASSERT(m_state.state == State::Scheduled);
        m_state.state = State::InProgress;

        ASSERT(!reasons.contains(CompositionReason::RenderingUpdate) || !m_state.isWaitingForTiles);
#if PLATFORM(HAIKU)
        m_lastRenderTimestamp = MonotonicTime::now();
        m_inProgressSinceHaiku = m_lastRenderTimestamp;
        m_frameDueHaiku = m_nextFrameDueHaiku ? m_nextFrameDueHaiku : m_lastRenderTimestamp;
        ++m_renderCountHaiku;
#endif
    }
#if PLATFORM(HAIKU)
    const bool traceUpdateWait = shouldNotifiyDidComposite && traceUpdateWaitHaiku();
    const auto updateStartedAt = traceUpdateWait ? MonotonicTime::now() : MonotonicTime { };
    MonotonicTime updateFlushStartedAt;

    const bool traceTiming = traceCompositorTiming();
    const bigtime_t startedAt = traceTiming ? system_time() : 0;
    // Every frame's time, for the browser's debugging tools.
    const bigtime_t frameStartedHaiku = system_time();
#endif

#if USE(TEXTURE_MAPPER)
#if PLATFORM(HAIKU)
    testContextLossHaiku();
#endif
    if (!m_context || !m_context->makeContextCurrent()) {
#if PLATFORM(HAIKU)
        contextLostHaiku();
#endif
        return;
    }
#endif
#if USE(SUMMIT) && !USE(TEXTURE_MAPPER)
    if (checkContextLossSkia()) {
        contextLostSkia();
        return;
    }
#endif

    std::optional<CoordinatedSceneState::RenderingUpdate> renderingUpdate;
    if (renderingUpdateID) {
        renderingUpdate = m_sceneState->takeRenderingUpdate();
        if (renderingUpdate) {
            ASSERT(renderingUpdate->id == *renderingUpdateID);
            if (renderingUpdate->viewportSize) {
                m_viewportSize = renderingUpdate->viewportSize->size;
                m_deviceScaleFactor = renderingUpdate->viewportSize->deviceScaleFactor;
            }
        }
    }

    auto flushCompositingState = [&] {
        WTFBeginSignpost(this, FlushCompositingState);
        if (m_sceneState->flushCompositingState(reasons, WTF::move(renderingUpdate)) == CoordinatedSceneState::ChangedPreRenderedTiles::Yes)
            preRenderedTilesDidChange();
        WTFEndSignpost(this, FlushCompositingState);
    };

    if (m_viewportSize.isEmpty()) {
        // Nothing can be painted while the viewport is empty, for example while the view has no height.
        // Still commit the layer state and complete the rendering update, so that the next one, which
        // applies the new size when the view gets one, can run. No frame is sent, so frameComplete() is
        // not called for this composition: call it here to leave the InProgress state.
        flushCompositingState();
        if (shouldNotifiyDidComposite)
            m_didCompositeRunLoopObserver->schedule(&RunLoop::mainSingleton());
        frameComplete();
        return;
    }

    m_surface->willRenderFrame(m_viewportSize);
#if PLATFORM(HAIKU)
    const bigtime_t surfaceAt = traceTiming ? system_time() : 0;
#endif

    RunLoop::mainSingleton().dispatch([this, protectedThis = Ref { *this }] {
        if (m_layerTreeHost)
            m_layerTreeHost->willRenderFrame();
    });

#if PLATFORM(HAIKU)
    if (traceTiming) {
        CoordinatedBackingStoreTile::setCountsUpdatesHaiku(true);
        TextureMapper::setCountsDrawsHaiku(true);
    }
#if USE(TEXTURE_MAPPER)
    // Until the shader warm-up starts, the tile counts say when a frame first
    // shows the page's tiles.
    else
        CoordinatedBackingStoreTile::setCountsUpdatesHaiku(!m_shaderWarmupStartedHaiku);
#endif
    // SUMMIT_TILE_UPLOAD_BUDGET_MS: how long a composition uploads tiles it
    // does not show (CoordinatedBackingStore::processPendingUpdates); 0
    // uploads every tile in the composition that receives it, as before.
    static const bigtime_t uploadBudget = [] {
        const char* value = std::getenv("SUMMIT_TILE_UPLOAD_BUDGET_MS");
        return static_cast<bigtime_t>((value && *value ? std::max(0.0, std::atof(value)) : 3.0) * 1000);
    }();
    CoordinatedBackingStore::setUploadDeadlineHaiku(uploadBudget ? system_time() + uploadBudget : 0);
    CoordinatedBackingStore::setViewportHaiku(IntRect({ }, m_viewportSize));
    if (traceUpdateWait)
        updateFlushStartedAt = MonotonicTime::now();

    bool notifiedAfterCommit = false;
    if (shouldNotifiyDidComposite && overlapsRenderingHaiku() && !m_updateWaitsForFrameHaiku.load()) {
        WTFBeginSignpost(this, FlushCompositingState);
        auto changedPreRenderedTiles = m_sceneState->flushCompositingStateHaiku(reasons, WTF::move(renderingUpdate), [&] {
            // The scene is taken: the grid the page's next update keeps to
            // (stored again below) is this frame's.
            if (framesKeepToGridHaiku() && m_minimumFrameInterval && m_frameDueHaiku) {
                m_frameIntervalHaiku.store(m_minimumFrameInterval.seconds());
                m_flushedFrameDueHaiku.store(m_frameDueHaiku.secondsSinceEpoch().seconds());
            }
            if (traceUpdateWait) {
                Locker locker { m_state.lock };
                m_updateTimesHaiku.started = updateStartedAt;
                m_updateTimesHaiku.flushStarted = updateFlushStartedAt;
                m_updateTimesHaiku.tileUpdatesStarted = MonotonicTime::now();
                m_updateTimesHaiku.releasedAfterCommit = true;
            }
            m_didCompositeRunLoopObserver->schedule(&RunLoop::mainSingleton());
            notifiedAfterCommit = true;
        });
        if (changedPreRenderedTiles == CoordinatedSceneState::ChangedPreRenderedTiles::Yes)
            preRenderedTilesDidChange();
        WTFEndSignpost(this, FlushCompositingState);
    } else
        flushCompositingState();

    // Before the scroll sample for the next frame below, which the trace
    // would otherwise show ahead of this frame.
    const auto sceneTakenAt = MonotonicTime::now();
    // This frame's scene is taken: what the scrolling thread changes from now
    // on is shown by the next one, and its scroll animations are sampled at
    // the time that one is due. The page's rendering updates start just
    // after the frames' due times (RenderingUpdateScheduler).
    if (framesKeepToGridHaiku() && m_minimumFrameInterval && m_frameDueHaiku) {
        m_frameIntervalHaiku.store(m_minimumFrameInterval.seconds());
        m_flushedFrameDueHaiku.store(m_frameDueHaiku.secondsSinceEpoch().seconds());
#if ENABLE(ASYNC_SCROLLING) && ENABLE(SCROLLING_THREAD)
        // SUMMIT_SCROLL_FRAME_SAMPLE=0 leaves it to the refresh timer
        // (EventDispatcher::compositorDidFlushFrameHaiku()).
        static const bool samplesOnFlush = [] {
            const char* value = getenv("SUMMIT_SCROLL_FRAME_SAMPLE");
            return !value || strcmp(value, "0");
        }();
        if (samplesOnFlush && nextFrameTimeHaiku(MonotonicTime::now()))
            WebProcess::singleton().eventDispatcher().compositorDidFlushFrameHaiku();
#endif
    }
    if (traceScrollFramesHaiku()) {
        std::fprintf(stderr, "Summit frame flush: at=%lld due=%lld\n",
            static_cast<long long>(sceneTakenAt.secondsSinceEpoch().microseconds()),
            static_cast<long long>(m_frameDueHaiku.secondsSinceEpoch().microseconds()));
    }
    const bigtime_t flushedAt = traceTiming ? system_time() : 0;
    const auto tileUpdates = CoordinatedBackingStoreTile::takeUpdateStatsHaiku();
    const bool deferredUploads = CoordinatedBackingStore::takeHasDeferredUploadsHaiku();
#else
    flushCompositingState();
#endif

#if USE(SUMMIT) && OS(ANDROID)
    const auto paintStartAndroid = traceCompositionsAndroid() ? MonotonicTime::now() : MonotonicTime { };
#endif
    WTFBeginSignpost(this, PaintToGLContext);
#if USE(SUMMIT) && !USE(TEXTURE_MAPPER)
    m_frameChangedNothingSummit = false;
#endif
    const auto targetContents = paintToCurrentGLContext(reasons);
    WTFEndSignpost(this, PaintToGLContext);
#if USE(SUMMIT) && !USE(TEXTURE_MAPPER)
    // A frame that only an animation asked for, whose damage is empty, changed nothing on screen: the animation
    // runs on a layer out of sight (GitHub's loading shimmer far below the fold kept a page that looked still at
    // 60 frames a second, Chrome at none). It is not presented, which spares the UI process's transaction and
    // SurfaceFlinger's composition, and the next frame comes a refresh later, as one presented would.
    if (reasons.containsOnly({ CompositionReason::Animation }) && m_frameChangedNothingSummit
        && m_surface->discardUnchangedFrameSummit(targetContents)) {
        m_workQueue->dispatchAfter(1_s / 60, [this, protectedThis = Ref { *this }] {
            frameComplete();
        });
        RunLoop::mainSingleton().dispatch([this, protectedThis = Ref { *this }] {
            if (m_layerTreeHost)
                m_layerTreeHost->didRenderFrame();
        });
        return;
    }
#endif
#if PLATFORM(HAIKU)
    const auto paintedAtHaiku = traceUpdateWait ? MonotonicTime::now() : MonotonicTime { };
    const bigtime_t paintedAt = traceTiming ? system_time() : 0;
#if USE(TEXTURE_MAPPER)
    const auto drawStats = TextureMapper::takeDrawStatsHaiku();
#endif
    unsigned texturelessTiles = 0;
    const unsigned waitingTiles = WebCore::summitTakeTileHolesHaiku(texturelessTiles);
#endif

    updateFPSCounter();

    WTFEmitSignpost(this, DidRenderFrame, "reasons: %s", makeUTF8CString(reasonsToString(reasons)));

#if USE(TEXTURE_MAPPER)
    if (m_context)
        m_context->swapBuffers();
#else
    PlatformDisplay::sharedDisplay().skiaGLContext()->swapBuffers();
#endif

#if PLATFORM(HAIKU)
    const bigtime_t swappedAt = traceTiming ? system_time() : 0;
#endif
#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
    if (m_context->checkForContextLoss()) {
        contextLostHaiku();
        return;
    }
#endif
    m_surface->didRenderFrame(targetContents);
#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
    if (m_context->checkForContextLoss()) {
        contextLostHaiku();
        return;
    }
#endif
#if PLATFORM(HAIKU)
    if (notifiedAfterCommit)
        shouldNotifiyDidComposite = false;
    if (traceUpdateWait && shouldNotifiyDidComposite) {
        auto presentedAt = MonotonicTime::now();
        Locker locker { m_state.lock };
        m_updateTimesHaiku.started = updateStartedAt;
        m_updateTimesHaiku.flushStarted = updateFlushStartedAt;
        m_updateTimesHaiku.tileUpdatesStarted = m_sceneState->tileUpdatesStartedAtHaiku();
        m_updateTimesHaiku.flushed = sceneTakenAt;
        m_updateTimesHaiku.painted = paintedAtHaiku;
        m_updateTimesHaiku.presented = presentedAt;
    }
#endif
    if (shouldNotifiyDidComposite)
        m_didCompositeRunLoopObserver->schedule(&RunLoop::mainSingleton());
#if USE(SUMMIT) && OS(ANDROID)
    const auto beforeSendAndroid = traceCompositionsAndroid() ? MonotonicTime::now() : MonotonicTime { };
#endif
#if PLATFORM(HAIKU)
    const bigtime_t readAt = traceTiming ? system_time() : 0;
#endif
    m_surface->sendFrame();
#if USE(SUMMIT) && OS(ANDROID)
    if (traceCompositionsAndroid()) {
        auto now = MonotonicTime::now();
        std::fprintf(stderr, "Summit composition: at=%.3f reasons=0x%x sinceShown=%.2f paint=%.2f swap=%.2f send=%.2f\n",
            now.secondsSinceEpoch().milliseconds(), static_cast<unsigned>(reasons.toRaw()),
            s_lastFrameCompleteAndroid ? (paintStartAndroid - s_lastFrameCompleteAndroid).milliseconds() : -1.0,
            (beforeSendAndroid - paintStartAndroid).milliseconds(), 0.0, (now - beforeSendAndroid).milliseconds());
    }
#endif
#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
    m_lastFrameSentHaiku = MonotonicTime::now();
    if (m_contextRecoveryStartedHaiku) {
        WTFLogAlways("Summit compositor: recovered frame sent after %.3f s", (m_lastFrameSentHaiku - m_contextRecoveryStartedHaiku).seconds());
        m_contextRecoveryStartedHaiku = { };
    }
    if (m_renderCountHaiku == 1)
        SUMMIT_STARTUP_TRACE("first frame sent");
    if (!m_shaderWarmupStartedHaiku && (tileUpdates.tiles || m_renderCountHaiku >= 30)) {
        m_shaderWarmupStartedHaiku = true;
        SUMMIT_STARTUP_TRACE("first frame with tiles sent");
        static const bool warmsShaders = [] {
            const char* value = getenv("SUMMIT_WARM_SHADERS");
            return !value || strcmp(value, "0");
        }();
        // 16 programs after the first two; the TextureMapper stops earlier
        // once its budget is spent.
        if (warmsShaders) {
            m_workQueue->dispatch([this, protectedThis = Ref { *this }] {
                warmShaderProgramsHaiku(16, true);
            });
        }
    }
#endif
#if PLATFORM(HAIKU)
    if (traceTiming)
        std::fprintf(stderr, "Summit compositor timing: pid=%d at=%lld async=%d update=%d surface=%.1f flush=%.1f paint=%.1f send=%.1f total=%.1f tiles=%u newTextures=%u tileMpx=%.2f paintWait=%.1f texture=%.1f upload=%.1f swap=%.1f read=%.1f ipc=%.1f deferred=%d draws=%u blended=%u intoSurfaces=%u surfaces=%u blurs=%u drawMpx=%.1f blendedMpx=%.1f transparentTiles=%u waitingInView=%u texturelessInView=%u drawCpu=%.1f stencilClips=%u poolNew=%u gpuTextures=%u culled=%u culledMpx=%.1f backdropHits=%u backdropMisses=%u\n",
            static_cast<int>(getpid()), static_cast<long long>(startedAt), reasons.contains(CompositionReason::AsyncScrolling),
            reasons.contains(CompositionReason::RenderingUpdate), (surfaceAt - startedAt) / 1000.0,
            (flushedAt - surfaceAt) / 1000.0, (paintedAt - flushedAt) / 1000.0,
            (system_time() - paintedAt) / 1000.0, (system_time() - startedAt) / 1000.0,
            tileUpdates.tiles, tileUpdates.newTextures, tileUpdates.megapixels, tileUpdates.paintWaitMs, tileUpdates.textureMs, tileUpdates.uploadMs,
            (swappedAt - paintedAt) / 1000.0, (readAt - swappedAt) / 1000.0, (system_time() - readAt) / 1000.0, deferredUploads,
            drawStats.draws, drawStats.blendedDraws, drawStats.drawsIntoSurfaces, drawStats.surfaceBinds, drawStats.blurPasses, drawStats.megapixels, drawStats.blendedMegapixels, tileUpdates.transparentTiles, waitingTiles, texturelessTiles, drawStats.drawMs, drawStats.stencilClips, WebCore::takeCreatedPoolTexturesHaiku(), WebCore::takeTextureAllocationsHaiku(),
            drawStats.culled, drawStats.culledMegapixels, drawStats.backdropCacheHits, drawStats.backdropCacheMisses);
    // The tiles that were left over are uploaded by the compositions that
    // follow, which this asks for in case nothing else does.
    if (deferredUploads)
        requestComposition(CompositionReason::Animation);
    ProcessDiagnosticsHaiku::frameRendered(frameStartedHaiku, system_time() - frameStartedHaiku,
        reasons.contains(CompositionReason::AsyncScrolling));
#endif

    RunLoop::mainSingleton().dispatch([this, protectedThis = Ref { *this }] {
        if (m_layerTreeHost)
            m_layerTreeHost->didRenderFrame();
    });
}

void ThreadedCompositor::requestCompositionForRenderingUpdate(uint64_t renderingUpdateID, Function<void()>&& didCompositeFunction)
{
    ASSERT(RunLoop::isMain());
    Locker locker { m_state.lock };
    m_state.reasons.add(CompositionReason::RenderingUpdate);
    m_state.renderingUpdateID = renderingUpdateID;
    ASSERT(!m_state.didCompositeRenderingUpdateFunction);
    m_state.didCompositeRenderingUpdateFunction = WTF::move(didCompositeFunction);
    if (m_sceneState->pendingTiles())
        m_state.isWaitingForTiles = true;
#if PLATFORM(HAIKU)
    if (traceUpdateWaitHaiku()) {
        m_updateTimesHaiku = { };
        m_updateTimesHaiku.requested = MonotonicTime::now();
        m_updateTimesHaiku.pendingTilesAtRequest = m_sceneState->pendingTiles();
    }
#endif
    scheduleUpdateLocked();
}

void ThreadedCompositor::requestComposition(CompositionReason reason)
{
    Locker locker { m_state.lock };
#if USE(SUMMIT) && OS(ANDROID)
    if (traceCompositionsAndroid())
        std::fprintf(stderr, "Summit composition request: at=%.3f reason=0x%x state=%d\n", MonotonicTime::now().secondsSinceEpoch().milliseconds(),
            static_cast<unsigned>(OptionSet<CompositionReason> { reason }.toRaw()), static_cast<int>(m_state.state));
#endif
    m_state.reasons.add(reason);
#if PLATFORM(HAIKU)
    if (traceCompositorTiming())
        std::fprintf(stderr, "Summit compositor request: pid=%d at=%lld async=%d update=%d state=%d waitingTiles=%d pendingTiles=%u timer=%d\n",
            static_cast<int>(getpid()), static_cast<long long>(system_time()), reason == CompositionReason::AsyncScrolling,
            reason == CompositionReason::RenderingUpdate, static_cast<int>(m_state.state),
            m_state.isWaitingForTiles, m_sceneState->pendingTiles(), m_state.isRenderTimerActive);
#endif
    scheduleUpdateLocked();
}

ASCIILiteral ThreadedCompositor::stateToString(ThreadedCompositor::State state)
{
    switch (state) {
    case State::Idle:
        return "Idle"_s;
    case State::Scheduled:
        return "Scheduled"_s;
    case State::InProgress:
        return "InProgress"_s;
    case State::ScheduledWhileInProgress:
        return "ScheduledWhileInProgress"_s;
    case State::Invalidated:
        return "Invalidated"_s;
    }
    RELEASE_ASSERT_NOT_REACHED();
}

void ThreadedCompositor::scheduleUpdateLocked()
{
    assertIsHeld(m_state.lock);
#if PLATFORM(HAIKU) && USE(TEXTURE_MAPPER)
    if (m_recoveringContextHaiku)
        return;
#endif
#if USE(SUMMIT) && !USE(TEXTURE_MAPPER)
    if (m_recoveringContextSkia)
        return;
#endif
    WTFEmitSignpost(this, ScheduleComposition, "reasons: %s, state: %s, waiting for tiles: %s, render timer active: %s", makeUTF8CString(reasonsToString(m_state.reasons)), stateToString(m_state.state).characters(), m_state.isWaitingForTiles ? "yes" : "no", m_state.isRenderTimerActive ? "yes" : "no");

    switch (m_state.state) {
    case State::Idle:
        m_state.state = State::Scheduled;
        if (!m_state.isWaitingForTiles && !m_suspendedCount.load())
            startRenderTimer();
        break;
    case State::Scheduled:
        if (!m_state.isRenderTimerActive && !m_suspendedCount.load())
            startRenderTimer();
        break;
    case State::InProgress:
        m_state.state = State::ScheduledWhileInProgress;
        break;
    case State::ScheduledWhileInProgress:
    case State::Invalidated:
        break;
    }
}

void ThreadedCompositor::frameComplete()
{
    ASSERT(m_workQueue->runLoop().isCurrent());
#if PLATFORM(HAIKU)
    if (testStallHaiku(TestStallHaiku::Frame))
        return;
#endif

#if USE(SUMMIT) && OS(ANDROID)
    if (traceCompositionsAndroid()) {
        s_lastFrameCompleteAndroid = MonotonicTime::now();
        std::fprintf(stderr, "Summit frame complete: at=%.3f\n", s_lastFrameCompleteAndroid.secondsSinceEpoch().milliseconds());
    }
#endif
    Locker locker { m_state.lock };
    WTFEmitSignpost(this, FrameComplete, "reasons: %s, state: %s, waiting for tiles: %s", makeUTF8CString(reasonsToString(m_state.reasons)), stateToString(m_state.state).characters(), m_state.isWaitingForTiles ? "yes" : "no");

    switch (m_state.state) {
    case State::Idle:
    case State::Scheduled:
    case State::Invalidated:
        break;
    case State::InProgress:
        if (m_state.reasons.contains(CompositionReason::RenderingUpdate) && m_state.isWaitingForTiles)
            m_state.state = State::Scheduled;
        else
            m_state.state = State::Idle;
        break;
    case State::ScheduledWhileInProgress:
        m_state.state = State::Scheduled;
        if (!isOnlyRenderingUpdatePendingAndWaitingForTiles() && !m_suspendedCount.load())
            startRenderTimer();
        break;
    }
}

#if PLATFORM(HAIKU)
void ThreadedCompositor::renderTargetReleased()
{
    ASSERT(m_workQueue->runLoop().isCurrent());

    Locker locker { m_state.lock };
    if (!std::exchange(m_isWaitingForRenderTarget, false))
        return;
    // The render timer stayed active while waiting; run it now.
    if (m_state.isRenderTimerActive && !m_suspendedCount.load())
        m_renderTimer.startOneShot(0_s);
}

// The page has asked for a composition and waited |waited| for it, which
// takes a frame or two. Pages on the X399 have stopped drawing for good while
// they kept running (keys typed into GitHub's issue form showed only after a
// tab switch, whose suspend() and resume() restart this pipeline). Say where
// the composition is stuck, then restart it from there: a composition that is
// due is rendered at once instead of waiting for its timer (the first report,
// on 1 October, found the timer armed and a minute overdue), tiles that never
// report back stop holding it, and a frame the UI process never confirmed
// counts as shown.
void ThreadedCompositor::recoverFromStallHaiku(Seconds waited)
{
    ASSERT(RunLoop::isMain());
    auto now = MonotonicTime::now();
    if (now - m_lastStallCheckHaiku < 1_s)
        return;
    m_lastStallCheckHaiku = now;
    if (m_stallCheckPendingHaiku.exchange(true)) {
        std::fprintf(stderr, "Summit compositor stall: pid=%d the compositor thread has run no task for %.1f s\n",
            static_cast<int>(getpid()), (now - m_stallCheckPostedAtHaiku).seconds());
        return;
    }
    m_stallCheckPostedAtHaiku = now;
    m_workQueue->dispatch([this, protectedThis = Ref { *this }, waited] {
        m_stallCheckPendingHaiku = false;
        bool completeFrame = false;
        bool renderNow = false;
        {
            Locker locker { m_state.lock };
            auto now = MonotonicTime::now();
            bool inProgress = m_state.state == State::InProgress || m_state.state == State::ScheduledWhileInProgress;
            std::fprintf(stderr, "Summit compositor stall: pid=%d page waited %.1f s; state=%s reasons=0x%x render timer %s, suspended=%u, waiting for tiles=%d (%u pending), waiting for a buffer=%d, did-composite pending=%d, frame in progress for %.1f s; render timer %s\n",
                static_cast<int>(getpid()), waited.seconds(), stateToString(m_state.state).characters(), static_cast<unsigned>(m_state.reasons.toRaw()),
                m_state.isRenderTimerActive ? "active" : "inactive", m_suspendedCount.load(),
                m_state.isWaitingForTiles, m_sceneState->pendingTiles(), m_isWaitingForRenderTarget,
                !!m_state.didCompositeRenderingUpdateFunction, inProgress ? (now - m_inProgressSinceHaiku).seconds() : 0.0,
                makeUTF8CString(describeTimerHaiku(m_renderTimer)).legacyCStringPointer());
            // An update the page asked for that nothing scheduled.
            if (m_state.state == State::Idle && m_state.didCompositeRenderingUpdateFunction) {
                m_state.reasons.add(CompositionReason::RenderingUpdate);
                scheduleUpdateLocked();
            }
            switch (m_state.state) {
            case State::Scheduled:
                // Composite now: the render timer is what did not fire.
                if (m_suspendedCount.load())
                    break;
                m_state.isWaitingForTiles = false;
                m_state.isRenderTimerActive = true;
                renderNow = true;
                break;
            case State::InProgress:
            case State::ScheduledWhileInProgress:
                completeFrame = now - m_inProgressSinceHaiku >= 1_s;
                break;
            case State::Idle:
            case State::Invalidated:
                break;
            }
        }
        if (completeFrame)
            frameComplete();
        if (renderNow) {
            m_renderTimer.stop();
            renderLayerTree();
        }
    });
}

// SUMMIT_TEST_COMPOSITOR_STALL=timer, =late or =frame, once after the first 100
// compositions, leaves the render timer unarmed, arms it an hour late (what
// the owner's stalled tab showed), or loses a frame confirmation: the stalls
// recoverFromStallHaiku() has to undo, made on purpose to check that it does.
bool ThreadedCompositor::testStallHaiku(TestStallHaiku kind)
{
    static const std::optional<TestStallHaiku> requested = []() -> std::optional<TestStallHaiku> {
        const char* value = std::getenv("SUMMIT_TEST_COMPOSITOR_STALL");
        if (value && !std::strcmp(value, "timer"))
            return TestStallHaiku::Timer;
        if (value && !std::strcmp(value, "late"))
            return TestStallHaiku::Late;
        if (value && !std::strcmp(value, "frame"))
            return TestStallHaiku::Frame;
        return std::nullopt;
    }();
    static std::atomic<bool> done { false };
    if (requested != kind || m_renderCountHaiku < 100 || done.exchange(true))
        return false;
    std::fprintf(stderr, "Summit compositor test: pid=%d losing the %s after composition %u\n", static_cast<int>(getpid()),
        kind == TestStallHaiku::Timer ? "render timer" : kind == TestStallHaiku::Late ? "render timer (armed an hour late)" : "frame confirmation", m_renderCountHaiku);
    return true;
}
#endif

RunLoop* ThreadedCompositor::runLoop()
{
    return m_surface ? &m_workQueue->runLoop() : nullptr;
}

void ThreadedCompositor::didCompositeRunLoopObserverFired()
{
    m_didCompositeRunLoopObserver->invalidate();
    Function<void()> didCompositeFunction;
    {
        Locker locker { m_state.lock };
        didCompositeFunction = std::exchange(m_state.didCompositeRenderingUpdateFunction, nullptr);
    }
    if (didCompositeFunction)
        didCompositeFunction();
}

void ThreadedCompositor::initializeFPSCounter()
{
    // When the envvar is set, the FPS is logged to the console, so it may be necessary to enable the
    // 'LogsPageMessagesToSystemConsole' runtime preference to see it.
    const auto showFPSEnvironment = String::fromLatin1(getenv("WEBKIT_SHOW_FPS"));
    bool ok = false;
    Seconds interval(showFPSEnvironment.toDouble(&ok));
    if (ok && interval) {
        m_fpsCounter.exposesFPS = true;
        m_fpsCounter.calculationInterval = interval;
    }

    // WEBKIT_DRAW_FPS=1 additionally renders the FPS as an on-screen overlay,
    // reusing the calculation interval (which WEBKIT_SHOW_FPS may override).
    if (const auto* drawFPSEnvironment = getenv("WEBKIT_DRAW_FPS")) {
        if (auto enabled = parseInteger<unsigned>(StringView::fromLatin1(drawFPSEnvironment)); enabled && *enabled) {
            m_fpsCounter.exposesFPS = true;
            m_fpsCounter.drawsFPS = true;
        }
    }
}

void ThreadedCompositor::updateFPSCounter()
{
    if (!m_fpsCounter.exposesFPS
#if USE(SYSPROF_CAPTURE)
        && !SysprofAnnotator::singletonIfCreated()
#elif USE(ATRACE_CAPTURE)
        && !ATraceAnnotator::isEnabled()
#endif
    )
        return;

    m_fpsCounter.frameCountSinceLastCalculation++;
    const Seconds delta = MonotonicTime::now() - m_fpsCounter.lastCalculationTimestamp;
    if (delta >= m_fpsCounter.calculationInterval) {
        m_fpsCounter.lastFPS = static_cast<int>(std::round(m_fpsCounter.frameCountSinceLastCalculation / delta.seconds()));
        WTFSetCounter(FPS, m_fpsCounter.lastFPS);
        if (m_fpsCounter.exposesFPS)
            m_fpsCounter.fps = m_fpsCounter.frameCountSinceLastCalculation / delta.seconds();
        m_fpsCounter.frameCountSinceLastCalculation = 0;
        m_fpsCounter.lastCalculationTimestamp += delta;
    } else if (m_fpsCounter.exposesFPS)
        m_fpsCounter.fps = std::nullopt;
}

static const SkFont& fpsCounterFont()
{
    static SkFont font = [] {
        constexpr unsigned defaultFontSize = 14;
        unsigned fontSize = defaultFontSize;
        if (const auto* fontSizeEnvvar = getenv("WEBKIT_DRAW_FPS_FONT_SIZE")) {
            if (auto value = parseInteger<unsigned>(StringView::fromLatin1(fontSizeEnvvar)); value && *value)
                fontSize = *value;
        }
        auto typeface = FontCache::forCurrentThread().fontManager().matchFamilyStyle("monospace", SkFontStyle::Bold());
        SkFont f(typeface, fontSize);
        f.setEdging(SkFont::Edging::kAntiAlias);
        f.setSubpixel(true);
        return f;
    }();
    return font;
}

// Scale the box padding with the font size so the overlay stays proportionate at large
// WEBKIT_DRAW_FPS_FONT_SIZE values (~3px at the default size of 14).
static float fpsCounterPadding()
{
    return fpsCounterFont().getSize() * 0.2f;
}

FloatRect ThreadedCompositor::fpsCounterRect() const
{
    return FloatRect(0, 0, m_fpsCounter.backgroundWidth, m_fpsCounter.backgroundHeight);
}

void ThreadedCompositor::updateFPSCounterGeometry()
{
    if (m_fpsCounter.lastFPS == m_fpsCounter.displayedFPS)
        return;

    m_fpsCounter.displayedFPS = m_fpsCounter.lastFPS;
    m_fpsCounter.fpsString = makeLossyASCIICString(String::number(m_fpsCounter.lastFPS));

    const auto& font = fpsCounterFont();
    SkRect textBounds;
    font.measureText(m_fpsCounter.fpsString.data(), m_fpsCounter.fpsString.length(), SkTextEncoding::kUTF8, &textBounds);

    const float padding = fpsCounterPadding();
    m_fpsCounter.backgroundWidth = textBounds.width() + padding * 2;
    m_fpsCounter.backgroundHeight = textBounds.height() + padding * 2;
    m_fpsCounter.textBaseline = -textBounds.fTop + padding;
}

IntRect ThreadedCompositor::takeFPSCounterDamage()
{
    // Nothing to repaint on the frames between counts, and drawFPSCounter() redraws the box regardless.
    if (m_fpsCounter.lastFPS == m_fpsCounter.displayedFPS)
        return { };

    updateFPSCounterGeometry();

    // The box drawn last frame is damaged too, since it shrinks when the count gets shorter.
    auto damage = enclosingIntRect(fpsCounterRect());
    damage.unite(std::exchange(m_fpsCounter.lastDrawnRect, damage));
    return damage;
}

void ThreadedCompositor::drawFPSCounter(SkCanvas& canvas)
{
    updateFPSCounterGeometry();

    // Drawn in device space at the top-left corner, matching the debug repaint
    // counter style used by SkiaCompositingLayer.
    SkAutoCanvasRestore autoRestore(&canvas, true);
    canvas.resetMatrix();

    SkPaint backgroundPaint;
    backgroundPaint.setColor(SK_ColorBLACK);
    backgroundPaint.setStyle(SkPaint::kFill_Style);
    canvas.drawRect(SkRect(fpsCounterRect()), backgroundPaint);

    SkPaint textPaint;
    textPaint.setColor(SK_ColorWHITE);
    textPaint.setAntiAlias(true);
    canvas.drawString(m_fpsCounter.fpsString.data(), fpsCounterPadding(), m_fpsCounter.textBaseline, fpsCounterFont(), textPaint);
}

void ThreadedCompositor::fillGLInformation(RenderProcessInfo&& info, CompletionHandler<void(RenderProcessInfo&&)>&& completionHandler)
{
    m_workQueue->dispatchSync([protectedThis = Ref { *this }, info = WTF::move(info), completionHandler = WTF::move(completionHandler)]() mutable {
        info.glRenderer = String::fromUTF8(reinterpret_cast<const char*>(glGetString(GL_RENDERER)));
        info.glVendor = String::fromUTF8(reinterpret_cast<const char*>(glGetString(GL_VENDOR)));
        info.glVersion = String::fromUTF8(reinterpret_cast<const char*>(glGetString(GL_VERSION)));
        info.glShadingVersion = String::fromUTF8(reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION)));
        info.glExtensions = String::fromUTF8(reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS)));

        auto eglDisplay = eglGetCurrentDisplay();
        info.eglVersion = String::fromUTF8(eglQueryString(eglDisplay, EGL_VERSION));
        info.eglVendor = String::fromUTF8(eglQueryString(eglDisplay, EGL_VENDOR));
        info.eglExtensions = makeString(unsafeSpan(eglQueryString(nullptr, EGL_EXTENSIONS)), ' ', unsafeSpan(eglQueryString(eglDisplay, EGL_EXTENSIONS)));

        RunLoop::mainSingleton().dispatch([info = WTF::move(info), completionHandler = WTF::move(completionHandler)]() mutable {
            completionHandler(WTF::move(info));
        });
    });
}

void ThreadedCompositor::releaseMemory(WTF::Critical critical)
{
    m_workQueue->dispatchSync([protectedThis = Ref { *this }, critical] {
        PlatformDisplay::sharedDisplay().skiaReleaseUnusedResources(critical);
    });
}

} // namespace WebKit

#endif // USE(COORDINATED_GRAPHICS)
