/*
 * Copyright (C) 2015, 2025 Igalia S.L.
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
#include "CoordinatedPlatformLayerBufferProxy.h"

#if USE(COORDINATED_GRAPHICS)
#include "CoordinatedPlatformLayer.h"
#include "CoordinatedPlatformLayerBuffer.h"
#include <wtf/threads/BinarySemaphore.h>

#if USE(SUMMIT)
#include <cstdio>
#include <cstdlib>
#include <cstring>
#endif

namespace WebCore {

Ref<CoordinatedPlatformLayerBufferProxy> CoordinatedPlatformLayerBufferProxy::create(Ref<CoordinatedPlatformLayer>&& layer)
{
    return adoptRef(*new CoordinatedPlatformLayerBufferProxy(WTF::move(layer)));
}

CoordinatedPlatformLayerBufferProxy::CoordinatedPlatformLayerBufferProxy(Ref<CoordinatedPlatformLayer>&& layer)
    : m_layer(WTF::move(layer))
#if ENABLE(VIDEO) && USE(GSTREAMER_GL)
    , m_compositingRunLoop(m_layer->compositingRunLoop())
#endif
{
}

CoordinatedPlatformLayerBufferProxy::~CoordinatedPlatformLayerBufferProxy()
{
    ASSERT(!m_layer);
#if ENABLE(VIDEO) && USE(GSTREAMER_GL)
    ASSERT(!m_compositingRunLoop);
#endif
}

#if USE(SUMMIT)
void CoordinatedPlatformLayerBufferProxy::invalidateKeepingLayerHaiku()
{
    assertIsMainThread();
    {
        Locker locker { m_handoverLockHaiku };
        m_invalidatedLayerHaiku = m_layer;
        m_invalidatedAtHaiku = MonotonicTime::now();
    }
    invalidate();
}
#endif

void CoordinatedPlatformLayerBufferProxy::invalidate()
{
    assertIsMainThread();
    m_layer = nullptr;
#if ENABLE(VIDEO) && USE(GSTREAMER_GL)
    m_compositingRunLoop = nullptr;
#endif
}

void CoordinatedPlatformLayerBufferProxy::setInitialDisplayBuffer(std::unique_ptr<CoordinatedPlatformLayerBuffer>&& buffer)
{
    assertIsMainThread();
    if (!m_layer)
        return;

    m_pendingBuffer = WTF::move(buffer);
}

std::unique_ptr<CoordinatedPlatformLayerBuffer> CoordinatedPlatformLayerBufferProxy::takePendingBuffer()
{
    assertIsMainThread();
    auto buffer = std::exchange(m_pendingBuffer, nullptr);
    return m_layer ? WTF::move(buffer) : nullptr;
}

void CoordinatedPlatformLayerBufferProxy::setDisplayBuffer(std::unique_ptr<CoordinatedPlatformLayerBuffer>&& buffer)
{
    if (RefPtr layer = m_layer)
        layer->setVideoContentsBuffer(WTF::move(buffer), CoordinatedPlatformLayer::RequireComposition::Yes);
}

#if USE(SUMMIT)
bool CoordinatedPlatformLayerBufferProxy::setDisplayBufferHaiku(std::unique_ptr<CoordinatedPlatformLayerBuffer>&& buffer)
{
    RefPtr layer = m_layer;
    if (!layer)
        return false;

    auto handover = layer->setVideoContentsBufferHaiku(WTF::move(buffer));
    layer->requestComposition(CompositionReason::VideoFrame);
    return handover.replacesUnshown;
}

static bool videoLayerTraceHaiku()
{
    static const bool traces = [] {
        const char* value = getenv("SUMMIT_VIDEO_LAYER_TRACE");
        return value && !strcmp(value, "1");
    }();
    return traces;
}

static bool handsOverLayersHaiku()
{
    static const bool handsOver = [] {
        const char* value = getenv("SUMMIT_VIDEO_LAYER_HANDOVER");
        return !value || strcmp(value, "0");
    }();
    return handsOver;
}

static constexpr Seconds handoverLimitHaiku = 2_s;

bool CoordinatedPlatformLayerBufferProxy::acceptsDisplayBufferHaiku() const
{
    if (m_layer)
        return true;
    if (!handsOverLayersHaiku())
        return false;
    Locker locker { m_handoverLockHaiku };
    return m_invalidatedLayerHaiku && MonotonicTime::now() - m_invalidatedAtHaiku < handoverLimitHaiku;
}

void CoordinatedPlatformLayerBufferProxy::takeOverFromHaiku(CoordinatedPlatformLayerBufferProxy& previous)
{
    assertIsMainThread();
    if (!handsOverLayersHaiku() || &previous == this)
        return;
    Vector<Ref<CoordinatedPlatformLayer>, 2> layers;
    {
        Locker locker { previous.m_handoverLockHaiku };
        // Layers the previous proxy still hands frames to: the compositor
        // may show any of them until a rendering update brings in ours.
        layers = previous.m_predecessorLayersHaiku;
        if (RefPtr layer = previous.m_layer ? previous.m_layer : previous.m_invalidatedLayerHaiku)
            layers.append(layer.releaseNonNull());
    }
    layers.removeAllMatching([&](auto& layer) {
        return layer.ptr() == m_layer.get();
    });
    // The oldest go first when YouTube is quicker than the compositor.
    static constexpr size_t maximumLayers = 4;
    if (layers.size() > maximumLayers)
        layers.removeAt(0, layers.size() - maximumLayers);
    if (layers.isEmpty())
        return;
    Locker locker { m_handoverLockHaiku };
    m_predecessorLayersHaiku = WTF::move(layers);
    m_tookOverAtHaiku = MonotonicTime::now();
    m_framesSinceTakeOverHaiku = 0;
    if (videoLayerTraceHaiku())
        fprintf(stderr, "Summit video layer: %p takes over from %zu layers (the newest %p)\n", m_layer.get(), m_predecessorLayersHaiku.size(), m_predecessorLayersHaiku.last().ptr());
}

// Hands the layer a buffer; true when the compositor had taken the one before.
static bool handToLayerHaiku(CoordinatedPlatformLayer& layer, std::unique_ptr<CoordinatedPlatformLayerBuffer>&& buffer, bool& replacesUnshown)
{
    auto handover = layer.setVideoContentsBufferHaiku(WTF::move(buffer));
    replacesUnshown = handover.replacesUnshown;
    layer.requestComposition(CompositionReason::VideoFrame);
    return handover.tookPrevious;
}

bool CoordinatedPlatformLayerBufferProxy::setDisplayBufferHaiku(const Function<std::unique_ptr<CoordinatedPlatformLayerBuffer>()>& makeBuffer)
{
    RefPtr layer = m_layer;
    Vector<Ref<CoordinatedPlatformLayer>, 2> predecessors;
    unsigned frames = 0;
    bool expired = false;
    {
        Locker locker { m_handoverLockHaiku };
        if (!layer) {
            // See acceptsDisplayBufferHaiku(): the old layer and those it
            // was still taking over from.
            if (!handsOverLayersHaiku() || !m_invalidatedLayerHaiku || MonotonicTime::now() - m_invalidatedAtHaiku >= handoverLimitHaiku)
                return false;
            predecessors = m_predecessorLayersHaiku;
            predecessors.append(*m_invalidatedLayerHaiku);
        } else if (!m_predecessorLayersHaiku.isEmpty()) {
            predecessors = m_predecessorLayersHaiku;
            frames = m_framesSinceTakeOverHaiku++;
            expired = MonotonicTime::now() - m_tookOverAtHaiku > handoverLimitHaiku;
        }
    }
    if (!layer) {
        for (auto& predecessor : predecessors) {
            bool ignored;
            handToLayerHaiku(predecessor, makeBuffer(), ignored);
        }
        return false;
    }
    bool replacesUnshown;
    // A first buffer is pending whether or not the layer is shown yet.
    const bool newLayerShows = handToLayerHaiku(*layer, makeBuffer(), replacesUnshown) && frames;
    if (predecessors.isEmpty())
        return replacesUnshown;

    if (!newLayerShows && !expired) {
        bool anyShows = false;
        for (auto& predecessor : predecessors) {
            bool ignored;
            anyShows |= handToLayerHaiku(predecessor, makeBuffer(), ignored);
        }
        return replacesUnshown && !anyShows;
    }
    if (videoLayerTraceHaiku())
        fprintf(stderr, "Summit video layer: %p handed over after %u frames (%s)\n", layer.get(), frames, newLayerShows ? "the new layer is shown" : "2 s passed");
    Locker locker { m_handoverLockHaiku };
    m_predecessorLayersHaiku.clear();
    return replacesUnshown;
}
#endif

#if ENABLE(VIDEO) && USE(GSTREAMER_GL)
void CoordinatedPlatformLayerBufferProxy::dropCurrentBufferWhilePreservingTexture(ShouldWait shouldWait)
{
    RefPtr layer = m_layer;
    if (!layer)
        return;

    RefPtr compositingRunLoop = m_compositingRunLoop;
    if (!compositingRunLoop)
        return;

    auto dropCurrentBuffer = [this, protectedThis = Ref { *this }] {
        if (RefPtr layer = m_layer)
            layer->replaceCurrentContentsBufferWithCopy();
    };

    if (shouldWait == ShouldWait::No) {
        compositingRunLoop->dispatch(WTF::move(dropCurrentBuffer));
        return;
    }

    BinarySemaphore semaphore;
    compositingRunLoop->dispatch([&semaphore, function = WTF::move(dropCurrentBuffer)]() mutable {
        function();
        semaphore.signal();
    });
    semaphore.wait();
}
#endif

#if !USE(TEXTURE_MAPPER)
sk_sp<GrContextThreadSafeProxy> CoordinatedPlatformLayerBufferProxy::threadSafeGrContext() const
{
    RefPtr layer = m_layer;
    return layer ? layer->threadSafeGrContext() : nullptr;
}
#endif

} // namespace WebCore

#endif // USE(COORDINATED_GRAPHICS)
