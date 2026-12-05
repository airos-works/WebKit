/*
 * Copyright (C) 2024 Igalia S.L.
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
#include "CoordinatedSceneState.h"

#if USE(COORDINATED_GRAPHICS)
#include <WebCore/CoordinatedPlatformLayer.h>
#include <wtf/MainThread.h>
#include <wtf/TZoneMallocInlines.h>

#if PLATFORM(HAIKU)
#include <WebCore/FloatSize.h>
#endif

namespace WebKit {
using namespace WebCore;

WTF_MAKE_TZONE_ALLOCATED_IMPL(CoordinatedSceneState);

CoordinatedSceneState::CoordinatedSceneState()
    : m_rootLayer(CoordinatedPlatformLayer::create())
{
    ASSERT(isMainRunLoop());
#if !USE(TEXTURE_MAPPER)
    m_committedLayers.add(m_rootLayer);
#endif
}

CoordinatedSceneState::~CoordinatedSceneState()
{
    ASSERT(m_layers.isEmpty());
#if USE(TEXTURE_MAPPER)
    ASSERT(m_pendingLayers.isEmpty());
    ASSERT(m_pendingLayersToRemove.isEmpty());
#else
    ASSERT(m_layersToAdd.isEmpty());
    ASSERT(m_layersToRemove.isEmpty());
#endif
    ASSERT(m_committedLayers.isEmpty());
}

void CoordinatedSceneState::setRootLayerChildren(Vector<Ref<CoordinatedPlatformLayer>>&& children)
{
    ASSERT(isMainRunLoop());

    {
        Locker locker { m_rootLayer->lock() };
        m_rootLayer->setChildren(WTF::move(children));
    }
    m_didChangeLayers = true;
}

void CoordinatedSceneState::addLayer(CoordinatedPlatformLayer& layer)
{
    assertIsMainThread();

#if USE(TEXTURE_MAPPER)
    m_layers.add(layer);
#else
    ASSERT(!m_layersToRemove.contains(layer));
    m_layers.add(layer);
    m_layersToAdd.add(layer);
#endif
    m_didChangeLayers = true;
}

void CoordinatedSceneState::removeLayer(CoordinatedPlatformLayer& layer)
{
    assertIsMainThread();

    m_layers.remove(layer);
#if !USE(TEXTURE_MAPPER)
    m_layersToAdd.remove(layer);
#endif
    m_layersToRemove.add(layer);
    m_didChangeLayers = true;
}

void CoordinatedSceneState::setViewportSize(const IntSize& size, float deviceScaleFactor)
{
    assertIsMainThread();

    {
        Locker locker { m_rootLayer->lock() };
        m_rootLayer->setSize(size);
    }

#if PLATFORM(HAIKU)
    // At a fractional scale (air/OS: 125 to 250 percent) a view covers the floor
    // or the ceiling of size * scale frame buffer pixels, depending on where it
    // lands. Frames have the ceiling, so drawn one to one they cover the view
    // anywhere (BWebKitView::Draw()).
    m_pendingViewportSize = { expandedIntSize(FloatSize(size).scaled(deviceScaleFactor)), deviceScaleFactor };
#else
    m_pendingViewportSize = { size.scaled(deviceScaleFactor), deviceScaleFactor };
#endif
}

void CoordinatedSceneState::didChangeLayerPendingScrollingPosition(CoordinatedPlatformLayer& layer)
{
    Locker locker { m_layersWithPendingScrollingPositionLock };
    ASSERT(!m_layersWithPendingScrollingPosition.contains(Ref { layer }));
    m_layersWithPendingScrollingPosition.append(layer);
}

bool CoordinatedSceneState::flush(uint64_t renderingUpdateID)
{
    assertIsMainThread();

    RenderingUpdate renderingUpdate(renderingUpdateID);
    renderingUpdate.viewportSize = std::exchange(m_pendingViewportSize, std::nullopt);

    bool didChangeLayers = m_didChangeLayers.exchange(false);
#if USE(TEXTURE_MAPPER)
    if (didChangeLayers) {
        Locker pendingLayersLock { m_pendingLayersLock };
        m_pendingLayers = m_layers;

        if (m_pendingLayersToRemove.isEmpty())
            m_pendingLayersToRemove = WTF::move(m_layersToRemove);
        else
            m_pendingLayersToRemove.addAll(std::exchange(m_layersToRemove, { }));
    }

    // The layers' state is taken from the layers themselves: the update only
    // says when the set of layers it made is committed.
    if (!didChangeLayers && !renderingUpdate.viewportSize)
        return false;
#else
    if (didChangeLayers) {
        renderingUpdate.layersAdded = WTF::move(m_layersToAdd);
        renderingUpdate.layersRemoved = WTF::move(m_layersToRemove);
    }

    if (m_rootLayer->commitPendingRenderingUpdateProperties())
        renderingUpdate.layersChanged.add(m_rootLayer);
    for (Ref layer : m_layers) {
        if (layer->commitPendingRenderingUpdateProperties())
            renderingUpdate.layersChanged.add(layer);
    }

    if (renderingUpdate.isEmpty())
        return false;
#endif

    Locker locker { m_renderingUpdatesQueueLock };
    m_renderingUpdatesQueue.append(WTF::move(renderingUpdate));
    return true;
}

void CoordinatedSceneState::commitPendingScrollingPositions()
{
    Locker stateLock { m_stateLock };

    Vector<Ref<CoordinatedPlatformLayer>> layers;
    {
        Locker pendingLayersLock { m_layersWithPendingScrollingPositionLock };
        layers = WTF::move(m_layersWithPendingScrollingPosition);
    }

    for (Ref layer : layers)
        layer->commitPendingScrollingPosition();
}

std::optional<CoordinatedSceneState::RenderingUpdate> CoordinatedSceneState::takeRenderingUpdate()
{
    Locker locker { m_renderingUpdatesQueueLock };
    // FIXME: For now the queue can only have at most one item because
    // we don't allow a layer flush until the previous composition has
    // finished.
    ASSERT(m_renderingUpdatesQueue.size() <= 1);
    if (m_renderingUpdatesQueue.isEmpty())
        return std::nullopt;

    return m_renderingUpdatesQueue.takeFirst();
}

#if USE(TEXTURE_MAPPER)
void CoordinatedSceneState::commitPendingLayers()
{
    ASSERT(!isMainRunLoop());
    Locker pendingLayersLock { m_pendingLayersLock };
    while (!m_pendingLayersToRemove.isEmpty()) {
        auto layer = m_pendingLayersToRemove.takeAny();
        layer->invalidateTarget();
    }

    if (!m_pendingLayers.isEmpty())
        m_committedLayers = WTF::move(m_pendingLayers);
}
#endif

CoordinatedSceneState::ChangedPreRenderedTiles CoordinatedSceneState::flushCompositingState(const OptionSet<CompositionReason>& reasons, std::optional<RenderingUpdate>&& renderingUpdate)
#if USE(SUMMIT)
{
    return flushCompositingStateHaiku(reasons, WTF::move(renderingUpdate), nullptr);
}

CoordinatedSceneState::ChangedPreRenderedTiles CoordinatedSceneState::flushCompositingStateHaiku(const OptionSet<CompositionReason>& reasons, std::optional<RenderingUpdate>&& renderingUpdate, const Function<void()>& didCommit)
#endif
{
    if (reasons.hasExactlyOneBitSet() && reasons.contains(CompositionReason::Animation)) {
#if USE(SUMMIT)
        if (didCommit)
            didCommit();
#endif
        return ChangedPreRenderedTiles::No;
    }

#if USE(TEXTURE_MAPPER)
    // The set of layers belongs to the rendering update that made it: a
    // composition for a scroll alone, while that update still waits for its
    // tiles, must not take it (Summit: on Reddit, which makes the layers of a
    // post's picture anew as the page changes around it, the picture was gone
    // for a frame or more of every such scroll).
    if (renderingUpdate)
        commitPendingLayers();

    Vector<Ref<CoordinatedPlatformLayer>, 16> layersWithPendingTileUpdates;
    m_rootLayer->flushCompositingState(reasons);
    for (auto& layer : m_committedLayers) {
        layer->flushCompositingState(reasons);
        if (layer->hasPendingBackingStoreTileUpdates())
            layersWithPendingTileUpdates.append(Ref { layer });
    }

    {
        Locker stateLock { m_stateLock };
        m_rootLayer->flushScrollingPositionChanges(reasons);
        for (auto& layer : m_committedLayers)
            layer->flushScrollingPositionChanges(reasons);
    }

#if USE(SUMMIT)
    m_tileUpdatesStartedAtHaiku = MonotonicTime::now();
    if (didCommit)
        didCommit();
#endif

    for (auto& layer : layersWithPendingTileUpdates)
        layer->processPendingBackingStoreTileUpdates();

    return ChangedPreRenderedTiles::No;
#else
    if (renderingUpdate) {
        for (auto& layer : renderingUpdate->layersRemoved) {
            layer->invalidateTarget();
            m_committedLayers.remove(layer);
        }

        for (auto& layer : renderingUpdate->layersAdded)
            m_committedLayers.add(layer);
    }

    Vector<Ref<CoordinatedPlatformLayer>, 16> layersWithPendingTileUpdates;
    for (auto& layer : m_committedLayers) {
        layer->flushCompositingState(reasons);
        if (layer->hasPendingBackingStoreTileUpdates())
            layersWithPendingTileUpdates.append(Ref { layer });
    }

    {
        Locker stateLock { m_stateLock };
        for (auto& layer : m_committedLayers)
            layer->flushScrollingPositionChanges(reasons);
    }

#if USE(SUMMIT)
    m_tileUpdatesStartedAtHaiku = MonotonicTime::now();
    if (didCommit)
        didCommit();
#endif

    if (layersWithPendingTileUpdates.isEmpty())
        return ChangedPreRenderedTiles::No;

    for (auto& layer : layersWithPendingTileUpdates)
        layer->processPendingBackingStoreTileUpdates();

    Locker locker { m_layersWithPreRenderedTilesLock };
    bool wasEmpty = m_layersWithPreRenderedTiles.isEmpty();
    for (auto& layer : layersWithPendingTileUpdates) {
        if (layer->hasPendingBackingStoreTileUpdates())
            m_layersWithPreRenderedTiles.add(layer);
    }
    return wasEmpty && !m_layersWithPreRenderedTiles.isEmpty() ? ChangedPreRenderedTiles::Yes : ChangedPreRenderedTiles::No;
#endif
}

void CoordinatedSceneState::invalidateCommittedLayers()
{
    ASSERT(!isMainRunLoop());
#if USE(TEXTURE_MAPPER)
    {
        Locker locker { m_renderingUpdatesQueueLock };
        m_renderingUpdatesQueue.clear();
    }
    commitPendingLayers();
    m_rootLayer->invalidateTarget();
#else
    {
        Locker locker { m_renderingUpdatesQueueLock };
        while (!m_renderingUpdatesQueue.isEmpty()) {
            auto renderingUpdate = m_renderingUpdatesQueue.takeFirst();
            for (auto& layer : renderingUpdate.layersAdded)
                m_committedLayers.add(layer);
        }
    }
#endif

    while (!m_committedLayers.isEmpty()) {
        auto layer = m_committedLayers.takeAny();
        layer->invalidateTarget();
    }
}

#if USE(SUMMIT)
#if USE(TEXTURE_MAPPER)
void CoordinatedSceneState::releaseCommittedLayersWhileHiddenHaiku()
{
    ASSERT(!isMainRunLoop());
    // A rendering update waiting for its composition is dropped with it
    // (ThreadedCompositor::releaseGraphicsWhileHiddenHaiku()): the page
    // sends its size and commits every layer again when it is shown.
    {
        Locker locker { m_renderingUpdatesQueueLock };
        m_renderingUpdatesQueue.clear();
    }
    commitPendingLayers();
    m_rootLayer->releaseTargetWhileHiddenHaiku();
    while (!m_committedLayers.isEmpty()) {
        auto layer = m_committedLayers.takeAny();
        layer->releaseTargetWhileHiddenHaiku();
    }
}
#endif

void CoordinatedSceneState::resetBackingStoresAfterContextLossHaiku()
{
    assertIsMainThread();
    Locker stateLock { m_stateLock };
    m_rootLayer->resetBackingStoreAfterContextLossHaiku();
    for (Ref layer : m_layers)
        layer->resetBackingStoreAfterContextLossHaiku();
#if !USE(TEXTURE_MAPPER)
    // The compositor gave up every committed layer (invalidateCommittedLayers()):
    // the next rendering update commits them all again.
    m_layersToAdd.add(m_rootLayer);
    for (Ref layer : m_layers)
        m_layersToAdd.add(WTF::move(layer));
#endif
    m_didChangeLayers = true;
}
#endif

void CoordinatedSceneState::invalidate()
{
    assertIsMainThread();

    // Root layer doesn't have client nor backing stores to invalidate.
    auto layers = WTF::move(m_layers);
    for (Ref layer : layers)
        layer->invalidateClient();

#if USE(TEXTURE_MAPPER)
    {
        Locker pendingLayersLock { m_pendingLayersLock };
        m_pendingLayers = { };
        m_pendingLayersToRemove = { };
    }
    m_layersToRemove = { };
#else
    // Layers detached since the last flush can still be referenced by the scrolling tree
    // until its next commit, so they must not keep a pointer to the client either.
    auto layersToRemove = WTF::move(m_layersToRemove);
    for (Ref layer : layersToRemove)
        layer->invalidateClient();

    m_layersToAdd = { };
#endif

    {
        Locker pendingLayersLock { m_layersWithPendingScrollingPositionLock };
        m_layersWithPendingScrollingPosition = { };
    }

#if !USE(TEXTURE_MAPPER)
    {
        Locker locker { m_layersWithPreRenderedTilesLock };
        m_layersWithPreRenderedTiles = { };
    }
#endif
}

void CoordinatedSceneState::waitUntilPaintingFinished()
{
    assertIsMainThread();

    for (auto& layer : m_layers)
        layer->waitUntilPaintingFinished();
}

void CoordinatedSceneState::willPaintTile()
{
    m_pendingTiles++;
}

void CoordinatedSceneState::didPaintTile()
{
    ASSERT(m_pendingTiles.load() > 0);
    m_pendingTiles--;
}

#if USE(TEXTURE_MAPPER)
// The TextureMapper layers do not tell of pre-rendered tiles
// (CoordinatedPlatformLayer::didPaintPreRenderedTile()): their compositions
// take them with the tiles of the update they are for.
CoordinatedSceneState::ChangedPreRenderedTiles CoordinatedSceneState::didPaintPreRenderedTile(WebCore::CoordinatedPlatformLayer&)
{
    return ChangedPreRenderedTiles::No;
}

CoordinatedSceneState::ChangedPreRenderedTiles CoordinatedSceneState::processLayersWithPreRenderedTiles(const Function<bool()>&)
{
    return ChangedPreRenderedTiles::No;
}
#else
CoordinatedSceneState::ChangedPreRenderedTiles CoordinatedSceneState::didPaintPreRenderedTile(WebCore::CoordinatedPlatformLayer& layer)
{
    Locker locker { m_layersWithPreRenderedTilesLock };
    bool wasEmpty = m_layersWithPreRenderedTiles.isEmpty();
    m_layersWithPreRenderedTiles.add(layer);
    return wasEmpty ? ChangedPreRenderedTiles::Yes : ChangedPreRenderedTiles::No;
}

CoordinatedSceneState::ChangedPreRenderedTiles CoordinatedSceneState::processLayersWithPreRenderedTiles(const Function<bool()>& shouldStopProcessingTiles)
{
    // Copy the list of layers because it can change while processing them.
    HashSet<Ref<CoordinatedPlatformLayer>> layers;
    {
        Locker locker { m_layersWithPreRenderedTilesLock };
        layers = WTF::move(m_layersWithPreRenderedTiles);
    }

    Vector<Ref<CoordinatedPlatformLayer>, 16> layersWithDelayedTileUpdates;
    for (Ref layer : layers) {
        // If layersWithDelayedTileUpdates is not empty, it's because we stopped processing pre-rendered tiles,
        // so just add the pending layers to layersWithDelayedTileUpdates to be re-added to m_layersWithPreRenderedTiles.
        if (!layersWithDelayedTileUpdates.isEmpty()) {
            layersWithDelayedTileUpdates.append(WTF::move(layer));
            continue;
        }

        bool wasStopped = layer->processPendingBackingStoreTileUpdatesIncludingPreRendered(shouldStopProcessingTiles);
        if (wasStopped)
            layersWithDelayedTileUpdates.append(WTF::move(layer));
    }

    // We didn't stop. If new pre-rendered tiles are ready, they already
    // scheduled a new task in the compositor.
    if (layersWithDelayedTileUpdates.isEmpty())
        return ChangedPreRenderedTiles::No;

    // Add the layers for which we stopped the updates back to m_layersWithPreRenderedTiles.
    Locker locker { m_layersWithPreRenderedTilesLock };
    bool wasEmpty = m_layersWithPreRenderedTiles.isEmpty();
    for (auto& layer : layersWithDelayedTileUpdates)
        m_layersWithPreRenderedTiles.add(WTF::move(layer));

    // Only re-schedule from the compositor if there weren't new pre-rendered tiles ready,
    // otherwise they already scheduled a new task in the compositor.
    return wasEmpty ? ChangedPreRenderedTiles::Yes : ChangedPreRenderedTiles::No;
}
#endif

} // namespace WebKit

#endif // USE(COORDINATED_GRAPHICS)
