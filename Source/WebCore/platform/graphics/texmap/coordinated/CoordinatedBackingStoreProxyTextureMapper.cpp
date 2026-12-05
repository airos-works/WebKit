/*
 * Copyright (C) 2010-2012 Nokia Corporation and/or its subsidiary(-ies)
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
 * along with this library; see the file COPYING.LIB.  If not, write to
 * the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301, USA.
 */

#include "config.h"
#include "CoordinatedBackingStoreProxy.h"

#if USE(COORDINATED_GRAPHICS) && USE(TEXTURE_MAPPER)
#include "CoordinatedAnimatedBackingStoreClient.h"
#include "CoordinatedPlatformLayer.h"
#include "CoordinatedTileBuffer.h"
#include "CoordinatedTileManager.h"
#include "GraphicsLayerCoordinated.h"
#include "PlatformDisplay.h"
#include "ProcessCapabilities.h"
#include <wtf/CheckedArithmetic.h>
#include <wtf/MathExtras.h>
#include <wtf/MemoryPressureHandler.h>
#include <wtf/SystemTracing.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/text/StringToIntegerConversion.h>

#if ENABLE(DAMAGE_TRACKING)
#include "Damage.h"
#endif

#if USE(SKIA)
#include "SkiaRecordingResult.h"
#endif

#if USE(SUMMIT)
#include <cstdio>
#include <cstdlib>
#endif

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(CoordinatedBackingStoreProxy);

static uint32_t generateTileID()
{
    static uint32_t id = 0;
    // We may get a zero ID due to wrap-around on overflow.
    if (++id)
        return id;
    return ++id;
}

CoordinatedBackingStoreProxy::Update::~Update() = default;

void CoordinatedBackingStoreProxy::Update::appendUpdate(Vector<uint32_t>&& tilesToCreate, Vector<TileUpdate>&& tilesToUpdate, Vector<uint32_t>&& tilesToRemove, HashMap<uint32_t, bool>&& tilesToUpdateVisibility)
{
    // Remove any creations or updates previously registered for tiles that are going to be removed now.
    if (!tilesToRemove.isEmpty() && (!m_tilesToCreate.isEmpty() || !m_tilesToUpdate.isEmpty() || !m_tilesToUpdateVisibility.isEmpty())) {
        Vector<uint32_t, 8> createdTilesRemoved;
        for (const auto& tileID : tilesToRemove) {
            if (m_tilesToCreate.removeAll(tileID))
                createdTilesRemoved.append(tileID);
            m_tilesToUpdate.removeAllMatching([tileID](auto& update) {
                return update.tileID == tileID;
            });
            m_tilesToUpdateVisibility.remove(tileID);
        }

        // Remove the removals of tiles also registered to be created.
        for (const auto& tileID : createdTilesRemoved)
            tilesToRemove.removeFirst(tileID);
    }

    if (m_tilesToCreate.isEmpty())
        m_tilesToCreate = WTF::move(tilesToCreate);
    else
        m_tilesToCreate.appendVector(WTF::move(tilesToCreate));

    if (m_tilesToUpdate.isEmpty())
        m_tilesToUpdate = WTF::move(tilesToUpdate);
    else
        m_tilesToUpdate.appendVector(WTF::move(tilesToUpdate));

    if (m_tilesToRemove.isEmpty())
        m_tilesToRemove = WTF::move(tilesToRemove);
    else
        m_tilesToRemove.appendVector(WTF::move(tilesToRemove));

    if (m_tilesToUpdateVisibility.isEmpty())
        m_tilesToUpdateVisibility = WTF::move(tilesToUpdateVisibility);
    else {
        for (const auto& item : tilesToUpdateVisibility)
            m_tilesToUpdateVisibility.set(item.key, item.value);
    }
}

void CoordinatedBackingStoreProxy::Update::waitUntilPaintingFinished()
{
    for (auto& update : m_tilesToUpdate)
        update.buffer->waitUntilPaintingFinished();
}

CoordinatedBackingStoreProxy::Tile::Tile(uint32_t id, IntRect&& tileRect)
    : id(id)
    , rect(WTF::move(tileRect))
    , dirtyRect(rect)
{
}

CoordinatedBackingStoreProxy::Tile::~Tile() = default;

Ref<CoordinatedBackingStoreProxy> CoordinatedBackingStoreProxy::create()
{
    return adoptRef(*new CoordinatedBackingStoreProxy());
}

CoordinatedBackingStoreProxy::~CoordinatedBackingStoreProxy()
{
    ASSERT(!m_animatedBackingStoreClient);
}

void CoordinatedBackingStoreProxy::invalidate(CoordinatedPlatformLayer& layer)
{
    setAffectedByTransformAnimation(false);

    UNUSED_PARAM(layer);
}

void CoordinatedBackingStoreProxy::setAffectedByTransformAnimation(bool affectedByTransformAnimation)
{
    if (affectedByTransformAnimation && !m_animatedBackingStoreClient)
        m_animatedBackingStoreClient = CoordinatedAnimatedBackingStoreClient::create();
    else if (!affectedByTransformAnimation && m_animatedBackingStoreClient) {
        m_animatedBackingStoreClient->invalidate();
        m_animatedBackingStoreClient = nullptr;
    }
}

#if ENABLE(DAMAGE_TRACKING)
OptionSet<CoordinatedBackingStoreProxy::UpdateResult> CoordinatedBackingStoreProxy::updateIfNeeded(const IntRect& unscaledVisibleRect, const FloatSize& unscaledSize, const FloatRect& unscaledViewportRect, float contentsScale, bool contentsOpaque, bool shouldCreateAndDestroyTiles, const Vector<IntRect, 1>& dirtyRegion, Damage& damage, CoordinatedPlatformLayer& layer)
#else
OptionSet<CoordinatedBackingStoreProxy::UpdateResult> CoordinatedBackingStoreProxy::updateIfNeeded(const IntRect& unscaledVisibleRect, const FloatSize& unscaledSize, const FloatRect& unscaledViewportRect, float contentsScale, bool contentsOpaque, bool shouldCreateAndDestroyTiles, const Vector<IntRect, 1>& dirtyRegion, CoordinatedPlatformLayer& layer)
#endif
{
    assertIsMainThread();
    ASSERT(layer.owner());
    Vector<uint32_t> tilesToCreate;
    Vector<uint32_t> tilesToRemove;
#if USE(SUMMIT)
    // Rounded up: a layer 65.5 CSS pixels tall is 131 device pixels at 2x,
    // and truncating left its last row without tiles, so never painted
    // (a box shadow's last row in the view transition tests, #195).
    IntSize unscaledContentsSize = expandedIntSize(unscaledSize);
#else
    IntSize unscaledContentsSize(unscaledSize);
#endif
    if (shouldCreateAndDestroyTiles) {
#if ENABLE(DAMAGE_TRACKING)
        createOrDestroyTiles(layer, unscaledVisibleRect, IntRect { { }, unscaledContentsSize }, enclosingIntRect(unscaledViewportRect).size(), contentsScale, layer.maxTextureSize(), damage, tilesToCreate, tilesToRemove);
#else
        createOrDestroyTiles(layer, unscaledVisibleRect, IntRect { { }, unscaledContentsSize }, enclosingIntRect(unscaledViewportRect).size(), contentsScale, layer.maxTextureSize(), tilesToCreate, tilesToRemove);
#endif
    }

    if (m_animatedBackingStoreClient)
        m_animatedBackingStoreClient->update(layer.owner(), unscaledViewportRect, m_coverRect, unscaledSize, contentsScale);

    if (!m_tiles.isEmpty())
        invalidateRegion(dirtyRegion);

    OptionSet<UpdateResult> result;
    if (m_pendingTileCreation)
        result.add(UpdateResult::TilesPending);

#if USE(SUMMIT)
    static bool traceTileCoverage = [] {
        const char* value = std::getenv("SUMMIT_TILE_COVERAGE_TRACE");
        return value && value[0] == '1' && !value[1];
    }();
    if (traceTileCoverage && unscaledSize.height() > 1000)
        std::fprintf(stderr, "Summit tile coverage: layer=%p size=%.0fx%.0f visible=%d,%d,%d,%d cover=%d,%d,%d,%d tiles=%u create=%u remove=%u pending=%d refresh=%d\n",
            &layer, unscaledSize.width(), unscaledSize.height(), unscaledVisibleRect.x(), unscaledVisibleRect.y(),
            unscaledVisibleRect.width(), unscaledVisibleRect.height(), m_coverRect.x(), m_coverRect.y(),
            m_coverRect.width(), m_coverRect.height(), static_cast<unsigned>(m_tiles.size()),
            static_cast<unsigned>(tilesToCreate.size()), static_cast<unsigned>(tilesToRemove.size()),
            m_pendingTileCreation, shouldCreateAndDestroyTiles);
#endif

#if USE(SKIA) && PLATFORM(HAIKU)
    // Only a tile in view holds up the composition of the page's
    // rendering update, and with it the next requestAnimationFrame:
    // pages that scroll themselves (Lenis, GSAP) jumped hundreds of
    // pixels at once while 50 tiles ahead of the scroll were painted
    // (getartcraft.com, 250 ms). The others are painted at a distance
    // from the view (CoordinatedTileManager), and the compositor takes
    // them once they are painted. SUMMIT_TILES_AHEAD_HOLD_UPDATE=1 waits
    // for all.
    static const bool tilesAheadHoldUpdate = [] {
        const char* value = getenv("SUMMIT_TILES_AHEAD_HOLD_UPDATE");
        return value && value[0] == '1' && !value[1];
    }();
    // So nothing slows down the repaints of tiles out of view, and the
    // painting threads take them only when no tile in view is waiting. A
    // page that repaints part of a large layer in every frame (a 3D view
    // and its controls on virtualhifi.com, with a window large enough
    // that the tiles in view kept the painters busy) queued a repaint of
    // each dirty tile out of view per frame faster than any was painted,
    // and the compositor keeps a tile's updates until all are painted:
    // the web process grew by 1 GB a second until the machine's memory
    // was gone. A tile out of view is repainted again only once its last
    // repaint is painted; until then it stays dirty, and the layer asks
    // for another update. SUMMIT_TILES_AHEAD_BACKPRESSURE=0 turns this off.
    static const bool tilesAheadBackpressure = [] {
        const char* value = getenv("SUMMIT_TILES_AHEAD_BACKPRESSURE");
        return !value || value[0] != '0' || value[1];
    }();
    auto holdsRenderingUpdate = [&](const Tile& tile) {
        return tilesAheadHoldUpdate || tile.rect.intersects(m_visibleRect);
    };
    auto isStillPaintingAhead = [&](const Tile& tile) {
        if (!tilesAheadBackpressure || holdsRenderingUpdate(tile) || !tile.paintingAheadHaiku)
            return false;
        auto state = tile.paintingAheadHaiku->paintingState();
        return state != CoordinatedTileBuffer::PaintingState::Complete && state != CoordinatedTileBuffer::PaintingState::Cancelled;
    };
    // How far a tile out of view is from it, in tiles, as createOrDestroyTiles() orders their creation:
    // the painting threads take the tiles in view first, then the nearest.
    IntPoint visibleCenterPosition = tilePositionForPoint(m_visibleRect.center());
    auto paintingDistance = [&](const Tile& tile) -> unsigned {
        if (holdsRenderingUpdate(tile))
            return 0;
        auto tilePosition = tilePositionForPoint(tile.rect.location());
        return std::max(1, std::max(std::abs(visibleCenterPosition.y() - tilePosition.y()), std::abs(visibleCenterPosition.x() - tilePosition.x())));
    };
    bool tilesWaitForPainting = false;
#endif

    auto& tileManager = layer.tileManager();

    IntRect tileDirtyRectUnion;
    unsigned dirtyTilesCount = 0;
    HashMap<uint32_t, bool> tilesToUpdateVisibility;
    for (auto& tile : m_tiles.values()) {
        if (tile.isDirty()) {
#if USE(SKIA) && PLATFORM(HAIKU)
            if (isStillPaintingAhead(tile)) {
                tilesWaitForPainting = true;
                continue;
            }
#endif
            tileDirtyRectUnion.unite(tile.dirtyRect);
            ++dirtyTilesCount;
        }
    }

    Vector<Update::TileUpdate> tilesToUpdate;
    if (dirtyTilesCount) {
        WTFBeginSignpost(this, UpdateTiles, "dirty tiles: %u", dirtyTilesCount);

#if USE(SKIA)
        // Record only once the whole layer.
        auto recording = tileManager.record(*layer.owner(), tileDirtyRectUnion, contentsOpaque, contentsScale, dirtyTilesCount);
#endif

        unsigned dirtyTileIndex = 0;
        for (auto& tile : m_tiles.values()) {
            if (!tile.isDirty())
                continue;
#if USE(SKIA) && PLATFORM(HAIKU)
            if (isStillPaintingAhead(tile))
                continue;
#endif

            WTFBeginSignpost(this, UpdateTile, "%u/%u, id: %d, rect: %ix%i+%i+%i, dirty: %ix%i+%i+%i", ++dirtyTileIndex, dirtyTilesCount, tile.id,
                tile.rect.x(), tile.rect.y(), tile.rect.width(), tile.rect.height(), tile.dirtyRect.x(), tile.dirtyRect.y(), tile.dirtyRect.width(), tile.dirtyRect.height());

#if USE(SKIA) && PLATFORM(HAIKU)
            // A tile in view is painted at distance 0: the composition of the rendering update waits for it.
            const unsigned distance = paintingDistance(tile);
            auto buffer = tileManager.scheduleReplay(*layer.owner(), recording, tile.rect, tile.dirtyRect, distance, false);
            tile.paintingAheadHaiku = distance ? RefPtr { buffer.ptr() } : nullptr;
#elif USE(SKIA)
            auto buffer = tileManager.scheduleReplay(*layer.owner(), recording, tile.rect, tile.dirtyRect, 0, false);
#else
            auto buffer = tileManager.schedulePaint(*layer.owner(), tile.dirtyRect, contentsOpaque, contentsScale);
#endif

            IntRect updateRect(tile.dirtyRect);
            updateRect.move(-tile.rect.x(), -tile.rect.y());
            tilesToUpdate.append({ tile.id, tile.rect, WTF::move(updateRect), WTF::move(buffer) });
            tile.markClean();
            result.add(UpdateResult::BuffersChanged);

            WTFEndSignpost(this, UpdateTile);
        }

#if !HAVE(OS_SIGNPOST) && !USE(SYSPROF_CAPTURE) && !USE(ATRACE_CAPTURE)
        UNUSED_VARIABLE(dirtyTileIndex);
#endif

        WTFEndSignpost(this, UpdateTiles);
    }

#if !HAVE(OS_SIGNPOST) && !USE(SYSPROF_CAPTURE) && !USE(ATRACE_CAPTURE)
    UNUSED_VARIABLE(dirtyTilesCount);
#endif
#if USE(SKIA) && PLATFORM(HAIKU)
    // Dirty tiles left for their last repaint to be painted get another
    // update, even if nothing else changes in the layer.
    if (tilesWaitForPainting)
        result.add(UpdateResult::TilesPending);
#endif

    if (tilesToCreate.isEmpty() && tilesToUpdate.isEmpty() && tilesToRemove.isEmpty() && tilesToUpdateVisibility.isEmpty())
        return result;

    result.add(UpdateResult::TilesChanged);
    {
        Locker locker { m_update.lock };
        m_update.pending.appendUpdate(WTF::move(tilesToCreate), WTF::move(tilesToUpdate), WTF::move(tilesToRemove), WTF::move(tilesToUpdateVisibility));
    }
    return result;
}

void CoordinatedBackingStoreProxy::invalidateRegion(const Vector<IntRect, 1>& dirtyRegion)
{
    for (const auto& contentsDirtyRect : dirtyRegion) {
        IntRect dirtyRect(mapFromContents(contentsDirtyRect));
        IntRect keepRectFitToTileSize = tileRectForPosition(tilePositionForPoint(m_keepRect.minXMinYCorner()));
        keepRectFitToTileSize.unite(tileRectForPosition(tilePositionForPoint(m_keepRect.maxXMaxYCorner() - IntSize(1, 1))));

        // Only iterate on the part of the rect that we know we might have tiles.
        IntRect coveredDirtyRect = intersection(dirtyRect, keepRectFitToTileSize);
        if (coveredDirtyRect.isEmpty())
            continue;
        forEachTilePositionInRect(coveredDirtyRect, [&](IntPoint&& position) {
            auto it = m_tiles.find(position);
            if (it == m_tiles.end())
                return;

            // Pass the full rect to each tile as coveredDirtyRect might not
            // contain them completely and we don't want partial tile redraws.
            it->value.addDirtyRect(dirtyRect);
        });
    }
}

#if ENABLE(DAMAGE_TRACKING)
void CoordinatedBackingStoreProxy::createOrDestroyTiles(CoordinatedPlatformLayer& layer, const IntRect& unscaledVisibleRect, const IntRect& unscaledContentsRect, const IntSize& unscaledViewportSize, float contentsScale, int maxTextureSize, Damage& damage, Vector<uint32_t>& tilesToCreate, Vector<uint32_t>& tilesToRemove)
#else
void CoordinatedBackingStoreProxy::createOrDestroyTiles(CoordinatedPlatformLayer& layer, const IntRect& unscaledVisibleRect, const IntRect& unscaledContentsRect, const IntSize& unscaledViewportSize, float contentsScale, int maxTextureSize, Vector<uint32_t>& tilesToCreate, Vector<uint32_t>& tilesToRemove)
#endif
{
    UNUSED_PARAM(layer);

    float coverAreaMultiplier = MemoryPressureHandler::singleton().isUnderMemoryPressure() ? 1.0f : 2.0f;
    bool contentsScaleChanged = m_contentsScale != contentsScale;
    m_contentsScale = contentsScale;

    IntRect contentsRect = mapFromContents(unscaledContentsRect);
    IntRect visibleRect = mapFromContents(unscaledVisibleRect);
    bool contentsRectChanged = contentsScaleChanged || m_contentsRect != contentsRect;
    bool geometryChanged = contentsRectChanged || m_visibleRect != visibleRect || m_coverAreaMultiplier != coverAreaMultiplier;
#if USE(SUMMIT)
    geometryChanged |= m_coverStaysInViewportHaiku != m_staysInViewportHaiku;
#endif
    if (!geometryChanged && !m_pendingTileCreation)
        return;

    auto removeTile = [&](Tile& tile) {
        tilesToRemove.append(tile.id);
    };

    if (geometryChanged) {
        m_contentsRect = contentsRect;
        m_visibleRect = visibleRect;
        m_coverAreaMultiplier = coverAreaMultiplier;
#if USE(SUMMIT)
        m_coverStaysInViewportHaiku = m_staysInViewportHaiku;
#endif

        bool tileSizeChanged = false;
        if (!m_contentsRect.isEmpty()) {
            auto tileSize = computeTileSize(unscaledViewportSize.scaled(m_contentsScale), maxTextureSize);
            tileSizeChanged = m_tileSize != tileSize;
            m_tileSize = WTF::move(tileSize);
        }

        if (tileSizeChanged || contentsScaleChanged || m_contentsRect.isEmpty()) {
            m_coverRect = { };
            m_keepRect = { };
            if (!m_tiles.isEmpty()) {
                for (auto& tile : m_tiles.values())
                    removeTile(tile);
                m_tiles.clear();
            }

            if (m_contentsRect.isEmpty())
                return;
        }
    }

    /* We must compute cover and keep rects using the visibleRect, instead of the rect intersecting the visibleRect with m_contentsRect,
     * because TBS can be used as a backing store of GraphicsLayer and the visible rect usually does not intersect with m_contentsRect.
     * In the below case, the intersecting rect is an empty.
     *
     *  +----------------+
     *  |                |
     *  | m_contentsRect |
     *  |       +--------|----------------------+
     *  |       | HERE   |  cover or keep       |
     *  +----------------+      rect            |
     *          |         +---------+           |
     *          |         | visible |           |
     *          |         |  rect   |           |
     *          |         +---------+           |
     *          |                               |
     *          |                               |
     *          +-------------------------------+
     *
     * We must create or keep the tiles in the HERE region.
     */

    auto [coverRect, keepRect] = computeCoverAndKeepRect();
    m_coverRect = WTF::move(coverRect);
    m_keepRect = WTF::move(keepRect);

    // Drop tiles outside the new keepRect.
    m_tiles.removeIf([&](auto& iter) {
        auto& tile = iter.value;
        if (!tile.rect.intersects(m_keepRect)) {
            removeTile(tile);
            return true;
        }
        return false;
    });

    IntPoint visibleCenterPosition = tilePositionForPoint(m_visibleRect.center());
    auto tileDistance = [&](const IntPoint& tilePosition) -> unsigned {
        if (m_visibleRect.intersects(tileRectForPosition(tilePosition)))
            return 0;

        return std::max(1, std::max(std::abs(visibleCenterPosition.y() - tilePosition.y()), std::abs(visibleCenterPosition.x() - tilePosition.x())));
    };

    if (m_coverRect.isEmpty())
        return;

    // Resize tiles at the edge in case the contents size has changed, but only do so
    // after having dropped tiles outside the keep rect.
    if (contentsRectChanged) {
        m_tiles.removeIf([&](auto& iter) {
            auto& tile = iter.value;
            auto expectedTileRect = tileRectForPosition(iter.key);
            if (expectedTileRect.isEmpty()) {
                removeTile(tile);
                return true;
            }

            if (expectedTileRect != tile.rect)
                tile.resize(expectedTileRect.size());
            return false;
        });
    }

    // Search for the tile position closest to the viewport center that does not yet contain a tile.
    // Which position is considered the closest depends on the tileDistance function.
    // Cover areas (in tiles) with minimum distance from the visible rect. If the visible rect is
    // not covered already it will be covered first in one go, due to the distance being 0 for tiles
    // inside the visible rect.
    Vector<IntPoint> tilePositionsToCreate;
    unsigned requiredTileCount = 0;
    double shortestDistance = std::numeric_limits<double>::infinity();
    forEachTilePositionInRect(m_coverRect, [&](IntPoint&& position) {
        if (m_tiles.contains(position))
            return;

        ++requiredTileCount;
        double distance = tileDistance(position);
        if (distance > shortestDistance)
            return;

        if (distance < shortestDistance) {
            tilePositionsToCreate.clear();
            shortestDistance = distance;
        }
        tilePositionsToCreate.append(position);
    });

    if (requiredTileCount) {
        requiredTileCount -= tilePositionsToCreate.size();

        for (const auto& position : tilePositionsToCreate) {
            auto tile = Tile(generateTileID(), tileRectForPosition(position));
#if ENABLE(DAMAGE_TRACKING)
            // All of the tile, in layer units: IntRect::scale() truncates the
            // position and the size, and at 175 % a tile of device rows
            // 512-1023 (layer rows 292.57-585.14) went in as 292-584. Its last
            // device rows were left out of the frame that brought it, and kept
            // what the frame before showed there: the white of a tile not yet
            // painted, a line across a dark page (Summit #227).
            FloatRect unscaledDirtyRect(tile.dirtyRect);
            unscaledDirtyRect.scale(1 / contentsScale);
            damage.add(enclosingIntRect(unscaledDirtyRect));
#endif
            tilesToCreate.append(tile.id);
            m_tiles.add(position, WTF::move(tile));
        }
    }

    // Re-call createTiles on a timer to cover the visible area with the newest shortest distance.
    m_pendingTileCreation = requiredTileCount;
}

// This is based on the same heuristics used by chromium to compute the tile size.
IntSize CoordinatedBackingStoreProxy::computeTileSize(const IntSize& viewportSize, int maxTextureSize) const
{
    static IntSize overridenTileSize;
    static std::once_flag onceFlag;
    std::call_once(onceFlag, [] {
        const char* tileSizeEnv = getenv("WEBKIT_LAYERS_TILE_SIZE");
        if (tileSizeEnv && *tileSizeEnv) {
            auto tokens = String::fromLatin1(tileSizeEnv).split('x');
            if (!tokens.isEmpty()) {
                int width = parseInteger<int>(tokens[0]).value_or(0);
                int height = tokens.size() > 1 ? parseInteger<int>(tokens[1]).value_or(0) : width;
                overridenTileSize = { width, height };
            }

            if (overridenTileSize.isEmpty())
                WTFLogAlways("Invalid value '%s' for WEBKIT_LAYERS_TILE_SIZE, ignoring", tileSizeEnv);
        }
    });
    if (!overridenTileSize.isEmpty())
        return overridenTileSize;

    IntSize tileSize;
#if USE(SUMMIT)
    // air/OS sizes its tiles as CPU tiles, painted on the GPU or not.
    const bool canUseAcceleratedTiles = false;
#else
    const bool canUseAcceleratedTiles = ProcessCapabilities::canUseAcceleratedBuffers();
#endif
    if (canUseAcceleratedTiles) {
        static constexpr int minGPUTileHeight = 256;

        auto gpuTileSize = [&](const IntSize& baseSize) -> IntSize {
            int width = baseSize.width();
            int divisor = 4;
            if (m_contentsRect.width() <= baseSize.width() / 2)
                divisor = 2;
            if (m_contentsRect.width() <= baseSize.width() / 4)
                divisor = 1;
            int height = roundUpToMultipleOfNonPowerOfTwo(divisor, baseSize.height()) / divisor;
            return { width, std::max(height, minGPUTileHeight) };
        };

        IntSize baseSize = viewportSize;
        tileSize = gpuTileSize(baseSize);

        // Use half-width tiles when the contents width is greater than computed tile size.
        if (m_contentsRect.width() > tileSize.width()) {
            baseSize.setWidth((baseSize.width() + 1) / 2);
            tileSize = gpuTileSize(baseSize);
        }
    } else {
#if USE(SUMMIT)
        // 256 pixels are 128 of the page's at 200%: 105 tiles to a window of
        // 3840x1756, and the graphics card takes 9 us for each tile it
        // draws whatever its size (2.4 ms for a layer of 105 tiles, 1.9 for
        // one of 32, 1.4 for one quad). A tile covers the same part of the
        // page at 200% as at 100%. SUMMIT_TILE_SCALING=0 keeps 256.
        static const bool scalesTiles = [] {
            const char* value = getenv("SUMMIT_TILE_SCALING");
            return !value || value[0] != '0' || value[1];
        }();
        const int tileScale = scalesTiles && m_contentsScale >= 1.5 ? 2 : 1;
        tileSize = { s_defaultCPUTileSize * tileScale, s_defaultCPUTileSize * tileScale };

        const int maxUntiledContentSize = 512 * tileScale;
#else
        tileSize = { s_defaultCPUTileSize, s_defaultCPUTileSize };

        static constexpr int maxUntiledContentSize = 512;
#endif
        // If the contents width is small, increase tile size vertically.
        if (m_contentsRect.width() < tileSize.width())
            tileSize.setHeight(maxUntiledContentSize);
        // If the contents height is small, increase tile size horizontally.
        if (m_contentsRect.height() < tileSize.height())
            tileSize.setWidth(maxUntiledContentSize);
        // If both are less than the untiled content size, use a single tile.
        if (m_contentsRect.width() < maxUntiledContentSize && m_contentsRect.height() < maxUntiledContentSize)
            tileSize = { maxUntiledContentSize, maxUntiledContentSize };
    }

    tileSize.clampToMaximumSize(m_contentsRect.size());
    if (maxTextureSize)
        tileSize.clampToMaximumSize({ maxTextureSize, maxTextureSize });

    return tileSize;
}

void CoordinatedBackingStoreProxy::adjustForContentsRect(IntRect& rect) const
{
    IntRect bounds = m_contentsRect;
    IntSize candidateSize = rect.size();

    rect.intersect(bounds);

    if (rect.size() == candidateSize)
        return;

    /*
     * In the following case, there is no intersection of the contents rect and the cover rect.
     * Thus the latter should not be inflated.
     *
     *  +----------------+
     *  | m_contentsRect |
     *  +----------------+
     *
     *          +-------------------------------+
     *          |          cover rect           |
     *          |         +---------+           |
     *          |         | visible |           |
     *          |         |  rect   |           |
     *          |         +---------+           |
     *          +-------------------------------+
     */
    if (rect.isEmpty())
        return;

    // Try to create a cover rect of the same size as the candidate, but within content bounds.
    int pixelsCovered = 0;
    if (!WTF::safeMultiply(candidateSize.width(), candidateSize.height(), pixelsCovered))
        pixelsCovered = std::numeric_limits<int>::max();

    if (rect.width() < candidateSize.width())
        rect.inflateY(((pixelsCovered / rect.width()) - rect.height()) / 2);
    if (rect.height() < candidateSize.height())
        rect.inflateX(((pixelsCovered / rect.height()) - rect.width()) / 2);

    rect.intersect(bounds);
}

std::pair<IntRect, IntRect> CoordinatedBackingStoreProxy::computeCoverAndKeepRect() const
{
#if USE(SUMMIT)
    // A layer that stays where it is in the viewport (fixed, and what moves
    // with it) shows the same part of itself however the page scrolls, so
    // tiles ahead of the scroll are never shown: they were only painted. A
    // dirty tile is painted again wherever it is, and at 175 % the
    // 1682x1682 radial-gradient glow behind rockstargames.com/VI's gallery,
    // recoloured from script at each section of the page, painted all 36 of
    // its tiles each time, 12 of them on the screen (78 % of the painting of
    // a scroll). Such a layer has tiles for what shows and a margin of an
    // eighth of a tile, which a layer that is moved now and then (by script,
    // a transition) gets new tiles beyond. SUMMIT_FIXED_LAYER_TILES_AHEAD=1
    // gives it tiles ahead of the scroll as before.
    static const bool fixedLayerTilesAhead = [] {
        const char* value = getenv("SUMMIT_FIXED_LAYER_TILES_AHEAD");
        return value && value[0] == '1' && !value[1];
    }();
    if (m_coverStaysInViewportHaiku && !fixedLayerTilesAhead) {
        IntRect coverRect = m_visibleRect;
        coverRect.inflateX(m_tileSize.width() / 8);
        coverRect.inflateY(m_tileSize.height() / 8);
        coverRect.intersect(m_contentsRect);
        return { coverRect, coverRect };
    }
#endif
    IntRect coverRect = m_visibleRect;
    IntRect keepRect = m_visibleRect;

    // If we cover more that the actual viewport we can be smart about which tiles we choose to render.
    if (m_coverAreaMultiplier > 1) {
        // The initial cover area covers equally in each direction, according to the coverAreaMultiplier.
        coverRect.inflateX(m_visibleRect.width() * (m_coverAreaMultiplier - 1) / 2);
        coverRect.inflateY(m_visibleRect.height() * (m_coverAreaMultiplier - 1) / 2);
        keepRect = coverRect;
        ASSERT(keepRect.contains(coverRect));
    }

    adjustForContentsRect(coverRect);

#if USE(SUMMIT)
    // The page's own layer is as wide as the viewport, so the area it may
    // cover goes into its height: tiles one and a half viewports above and
    // below what shows. A layer of a part of the page (a picture with a
    // filter behind it, a post's gallery) got tiles only once it was within
    // half a viewport, 400 pixels of the page: scrolled at an ordinary speed
    // it was in view before the page had painted it, and Reddit's pictures
    // came in as the black boxes they lie on. Such a layer now has tiles as
    // far out as the page around it. SUMMIT_LAYER_TILE_REACH=<viewports>
    // sets the distance, 0 the old one.
    static const float reach = [] {
        const char* value = getenv("SUMMIT_LAYER_TILE_REACH");
        return value && *value ? std::max(0.0, std::atof(value)) : 1.5;
    }();
    if (reach > 0 && m_coverAreaMultiplier > 1 && !m_visibleRect.isEmpty()
        && static_cast<int64_t>(m_contentsRect.width()) * m_contentsRect.height() <= 2 * static_cast<int64_t>(m_visibleRect.width()) * m_visibleRect.height()) {
        IntRect reachRect = m_visibleRect;
        reachRect.inflateX(m_visibleRect.width() * (m_coverAreaMultiplier - 1) / 2);
        reachRect.inflateY(m_visibleRect.height() * reach);
        reachRect.intersect(m_contentsRect);
        if (!reachRect.isEmpty())
            coverRect.unite(reachRect);
    }
#endif

    // The keep rect is an inflated version of the cover rect, inflated in tile dimensions.
    keepRect.unite(coverRect);
    keepRect.inflateX(m_tileSize.width() / 2);
    keepRect.inflateY(m_tileSize.height() / 2);
    keepRect.intersect(m_contentsRect);

    ASSERT(coverRect.isEmpty() || keepRect.contains(coverRect));
    return { WTF::move(coverRect), WTF::move(keepRect) };
}

CoordinatedBackingStoreProxy::Update CoordinatedBackingStoreProxy::takePendingUpdate()
{
    Locker locker { m_update.lock };
    return WTF::move(m_update.pending);
}

IntRect CoordinatedBackingStoreProxy::mapToContents(const IntRect& rect) const
{
    return enclosingIntRect(FloatRect(rect.x() / m_contentsScale,
        rect.y() / m_contentsScale,
        rect.width() / m_contentsScale,
        rect.height() / m_contentsScale));
}

IntRect CoordinatedBackingStoreProxy::mapFromContents(const IntRect& rect) const
{
    return enclosingIntRect(FloatRect(rect.x() * m_contentsScale,
        rect.y() * m_contentsScale,
        rect.width() * m_contentsScale,
        rect.height() * m_contentsScale));
}

IntRect CoordinatedBackingStoreProxy::tileRectForPosition(const IntPoint& position) const
{
    IntRect rect(position.x() * m_tileSize.width(),
        position.y() * m_tileSize.height(),
        m_tileSize.width(),
        m_tileSize.height());

    rect.intersect(m_contentsRect);
    return rect;
}

IntPoint CoordinatedBackingStoreProxy::tilePositionForPoint(const IntPoint& point) const
{
    int x = point.x() / m_tileSize.width();
    int y = point.y() / m_tileSize.height();
    return IntPoint(std::max(x, 0), std::max(y, 0));
}

void CoordinatedBackingStoreProxy::forEachTilePositionInRect(const IntRect& rect, NOESCAPE const Function<void(IntPoint&&)>& callback)
{
    auto topLeft = tilePositionForPoint(rect.minXMinYCorner());
    auto innerBottomRight = tilePositionForPoint(rect.maxXMaxYCorner() - IntSize(1, 1));
    for (int y = topLeft.y(); y <= innerBottomRight.y(); ++y) {
        for (int x = topLeft.x(); x <= innerBottomRight.x(); ++x)
            callback(IntPoint(x, y));
    }
}

void CoordinatedBackingStoreProxy::waitUntilPaintingFinished()
{
    Locker locker { m_update.lock };
    m_update.pending.waitUntilPaintingFinished();
}

} // namespace WebCore

#endif // USE(COORDINATED_GRAPHICS) && USE(TEXTURE_MAPPER)
