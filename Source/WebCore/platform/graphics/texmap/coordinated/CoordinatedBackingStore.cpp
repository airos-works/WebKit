/*
 Copyright (C) 2012 Nokia Corporation and/or its subsidiary(-ies)

 This library is free software; you can redistribute it and/or
 modify it under the terms of the GNU Library General Public
 License as published by the Free Software Foundation; either
 version 2 of the License, or (at your option) any later version.

 This library is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 Library General Public License for more details.

 You should have received a copy of the GNU Library General Public License
 along with this library; see the file COPYING.LIB.  If not, write to
 the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 Boston, MA 02110-1301, USA.
 */

#include "config.h"
#include "CoordinatedBackingStore.h"

#if USE(COORDINATED_GRAPHICS) && USE(TEXTURE_MAPPER)
#include "BitmapTexture.h"
#include "CoordinatedTileBuffer.h"
#include "GraphicsLayer.h"
#include "Region.h"
#include "TextureMapper.h"
#if USE(SUMMIT)
#include "TextureMapperLayer.h"
#endif
#include "TextureMapperFlags.h"
#include <wtf/SystemTracing.h>

#if PLATFORM(HAIKU)
#include <OS.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <wtf/Scope.h>
#endif

namespace WebCore {

void CoordinatedBackingStore::createTile(uint32_t id)
{
#if USE(SUMMIT)
    ++m_contentVersionHaiku;
#endif
    m_tiles.add(id, CoordinatedBackingStoreTile(m_scale));
}

void CoordinatedBackingStore::removeTile(uint32_t id)
{
#if USE(SUMMIT)
    ++m_contentVersionHaiku;
#endif
    ASSERT(m_tiles.contains(id));
    m_tiles.remove(id);
}

void CoordinatedBackingStore::updateTile(uint32_t id, const IntRect& sourceRect, const IntRect& tileRect, Ref<CoordinatedTileBuffer>&& buffer, const IntPoint& offset)
{
#if USE(SUMMIT)
    ++m_contentVersionHaiku;
#endif
    auto it = m_tiles.find(id);
    ASSERT(it != m_tiles.end());
    it->value.addUpdate({ WTF::move(buffer), sourceRect, tileRect, offset });
    m_hasPendingTileUpdates = true;
}

#if USE(SUMMIT)
static thread_local int64_t s_uploadDeadline;
static thread_local bool s_hasDeferredUploads;
static thread_local bool s_showsLateUpload;
static thread_local IntRect s_viewport;

void CoordinatedBackingStore::setUploadDeadlineHaiku(int64_t systemTime)
{
    s_uploadDeadline = systemTime;
}

void CoordinatedBackingStore::setViewportHaiku(const IntRect& viewport)
{
    s_viewport = viewport;
}

bool CoordinatedBackingStore::takeHasDeferredUploadsHaiku()
{
    return std::exchange(s_hasDeferredUploads, false);
}

bool CoordinatedBackingStore::takeShowsLateUploadHaiku()
{
    return std::exchange(s_showsLateUpload, false);
}

// Tiles a composition had to leave out where it draws: "waiting" ones have
// an update that was not uploaded, the others have no texture (nothing
// painted in them, or nothing received yet). SUMMIT_TILE_HOLE_TRACE=1 names
// the layer's store for each composition that leaves a waiting tile out.
static thread_local unsigned s_waitingTilesInClip;
static thread_local unsigned s_texturelessTilesInClip;

unsigned summitTakeTileHolesHaiku(unsigned& textureless)
{
    textureless = std::exchange(s_texturelessTilesInClip, 0);
    return std::exchange(s_waitingTilesInClip, 0);
}
#endif

void CoordinatedBackingStore::processPendingUpdates()
{
    if (!m_hasPendingTileUpdates)
        return;
#if USE(SUMMIT)
    ++m_contentVersionHaiku;
#endif

#if PLATFORM(HAIKU)
    // Uploading a tile costs about 50 us, and one rendering update of a page
    // that is being scrolled brings 60 to 600 of them: 3 to 90 ms in a
    // composition that has 16. Most of those tiles are outside the viewport,
    // painted ahead of the scroll or repainted because the page keeps them.
    // What the last composition showed of this layer, and a margin for the
    // distance a scroll covers until the next, is uploaded now.
    if (s_uploadDeadline && m_hasLastPaint) {
        static constexpr int margin = 256;
        // The viewport, not the last composition's clip: with damage
        // tracking that clip is often only what changed, and tiles in view
        // were taken for tiles outside it. A composition that had used its
        // budget before it reached such a layer left them again, so parts of
        // GitHub's issue list kept showing an earlier layout.
        const FloatRect inView = s_viewport.isEmpty() ? FloatRect(m_lastPaintClip) : FloatRect(s_viewport);
        FloatRect shown = inView;
        shown.inflate(margin);
        bool deferred = false;
        Vector<CoordinatedBackingStoreTile*, 64> others;
        for (auto& tile : m_tiles.values()) {
            if (!tile.hasPendingUpdates())
                continue;
            const bool affine = m_lastPaintTransform.isAffine();
            const FloatRect tileRect = affine ? m_lastPaintTransform.mapRect(tile.rectAfterPendingUpdates()) : FloatRect();
            // A tile in the margin that is still being painted is not in view yet.
            if (!affine || (tileRect.intersects(shown) && (tileRect.intersects(inView) || tile.pendingUpdatesArePainted()))) {
                tile.processPendingUpdates();
                if (m_hasDeferredTiles)
                    s_showsLateUpload = true;
            } else {
                // SUMMIT_UPLOAD_TRACE=1: tiles of large layers left for later.
                static const bool traceUploads = [] {
                    const char* value = getenv("SUMMIT_UPLOAD_TRACE");
                    return value && value[0] == '1' && !value[1];
                }();
                if (traceUploads && m_size.height() > 1000)
                    fprintf(stderr, "Summit upload: later store=%p size=%.0fx%.0f tile=%.0f,%.0f %.0fx%.0f shown at %.0f,%.0f %.0fx%.0f view=%.0fx%.0f painted=%d transform=%.2f,%.2f,%.0f,%.0f\n",
                        static_cast<void*>(this), m_size.width(), m_size.height(), tile.rectAfterPendingUpdates().x(), tile.rectAfterPendingUpdates().y(),
                        tile.rectAfterPendingUpdates().width(), tile.rectAfterPendingUpdates().height(), tileRect.x(), tileRect.y(), tileRect.width(), tileRect.height(),
                        inView.width(), inView.height(), tile.pendingUpdatesArePainted(), m_lastPaintTransform.a(), m_lastPaintTransform.d(), m_lastPaintTransform.e(), m_lastPaintTransform.f());
                others.append(&tile);
            }
        }
        for (auto* tile : others) {
            if (system_time() >= s_uploadDeadline) {
                deferred = true;
                break;
            }
            // Tiles painted ahead of the scroll do not hold up the page's
            // rendering update (CoordinatedBackingStoreProxy), so they can
            // still be painting: waiting for them here held up this
            // composition instead.
            if (!tile->pendingUpdatesArePainted()) {
                deferred = true;
                continue;
            }
            tile->processPendingUpdates();
            // An update a composition before this one left for later has no
            // damage of its own any more, and the transform that put it out
            // of view is the last paint's: after a resize or a jump in the
            // scroll position it can be in view. Without a full repaint the
            // frame kept the tile's earlier contents until the next scroll
            // (#133: blocks of an earlier layout on airos.works).
            if (m_hasDeferredTiles)
                s_showsLateUpload = true;
        }
        m_hasPendingTileUpdates = deferred;
        m_hasDeferredTiles = deferred;
        if (deferred)
            s_hasDeferredUploads = true;
        return;
    }
    if (m_hasDeferredTiles)
        s_showsLateUpload = true;
    m_hasDeferredTiles = false;
#endif

    for (auto& tile : m_tiles.values())
        tile.processPendingUpdates();

    m_hasPendingTileUpdates = false;
}

void CoordinatedBackingStore::resize(const FloatSize& size, float scale)
{
#if USE(SUMMIT)
    ++m_contentVersionHaiku;
#endif
#if USE(SUMMIT)
    // Where the last paint put the layer says nothing about tiles of another
    // size or scale: upload them all with the update that brings them.
    if (size != m_size || scale != m_scale)
        m_hasLastPaint = false;
#endif
    m_size = size;
    m_scale = scale;
}

void CoordinatedBackingStore::paintToTextureMapper(TextureMapper& textureMapper, const FloatRect& targetRect, const TransformationMatrix& transform, float opacity)
{
    if (m_tiles.isEmpty())
        return;

    ASSERT(!m_size.isZero());
    FloatRect layerRect = { { }, m_size };
    TransformationMatrix adjustedTransform = transform * TransformationMatrix::rectToRect(layerRect, targetRect);
#if USE(SUMMIT)
    const FloatRect clip = textureMapper.clipBounds();
    // A composition that draws only what changed clips to that; what the
    // layer shows is the widest clip it has been drawn with at this place.
    if (!m_hasLastPaint || m_lastPaintTransform != adjustedTransform || !m_lastPaintClip.contains(enclosingIntRect(clip)))
        m_lastPaintClip = enclosingIntRect(clip);
    m_lastPaintTransform = adjustedTransform;
    m_hasLastPaint = true;
    // Where a perspective transform puts a rectangle is not a rectangle.
    const bool cullsTiles = adjustedTransform.isAffine();
#endif

#if ENABLE(DAMAGE_TRACKING)
    const auto& frameDamage = textureMapper.damage();
    const auto canUseDamageToDrawTextureFragment = [&]() {
        return frameDamage
            && !frameDamage->isEmpty()
            && frameDamage->mode() != Damage::Mode::Full
            && adjustedTransform.isIdentity()
            && opacity == 1.0;
    }();
#endif

#if PLATFORM(HAIKU)
    unsigned waitingTiles = 0;
    auto reportHoles = makeScopeExit([&] {
        static const bool traceHoles = [] {
            const char* value = getenv("SUMMIT_TILE_HOLE_TRACE");
            return value && value[0] == '1' && !value[1];
        }();
        if (traceHoles && waitingTiles)
            fprintf(stderr, "Summit tile hole: at=%lld store=%p size=%.0fx%.0f scale=%.2f tiles=%u waiting=%u origin=%.0f,%.0f clip=%.0f,%.0f %.0fx%.0f\n",
                static_cast<long long>(system_time()), static_cast<void*>(this), m_size.width(), m_size.height(), m_scale, m_tiles.size(), waitingTiles,
                adjustedTransform.m41(), adjustedTransform.m42(), clip.x(), clip.y(), clip.width(), clip.height());
    });
#endif
    for (const auto& tile : m_tiles.values()) {
        ASSERT(tile.scale() == m_scale);
#if USE(SUMMIT)
        // A tile whose first upload was left for a later composition.
        if (!tile.canBePainted()) {
            if (!cullsTiles || adjustedTransform.mapRect(tile.hasPendingUpdates() ? tile.rectAfterPendingUpdates() : tile.rect()).intersects(clip)) {
                if (tile.hasPendingUpdates()) {
                    ++s_waitingTilesInClip;
                    ++waitingTiles;
                } else
                    ++s_texturelessTilesInClip;
            }
            continue;
        }
        // A layer keeps tiles for twice the viewport and more; each costs
        // a draw call (25 us in the driver) whether it shows or not. The
        // clip is what this composition draws: the viewport, or the part of
        // it that changed.
        if (cullsTiles && !adjustedTransform.mapRect(tile.rect()).intersects(clip))
            continue;
        // Under opaque contents or layers painted later (a playing video, an
        // opaque section of the page over this one).
        if (cullsTiles) {
            auto drawn = intersection(adjustedTransform.mapRect(tile.rect()), clip);
            if (TextureMapperLayer::isOccludedHaiku(drawn)) {
                TextureMapper::noteCulledHaiku(drawn);
                continue;
            }
        }
#endif
        const auto allEdgesExposed = allTileEdgesExposed(layerRect, tile.rect()) ? TextureMapper::AllEdgesExposed::Yes : TextureMapper::AllEdgesExposed::No;

#if ENABLE(DAMAGE_TRACKING)
        if (canUseDamageToDrawTextureFragment && allEdgesExposed == TextureMapper::AllEdgesExposed::No && tile.texture().isOpaque() && !tile.texture().filterOperation()) {
            const auto tileDamageRect = intersection(tile.rect(), frameDamage->bounds());
            if (!tileDamageRect.isEmpty()) {
                const auto sourceRect = FloatRect { FloatPoint { tileDamageRect.location() - tile.rect().location() }, tileDamageRect.size() };
                textureMapper.drawTextureFragment(tile.texture(), sourceRect, tileDamageRect);
            }

            continue;
        }
#endif
#if USE(SUMMIT)
        // Tiles side by side share an edge, but the GPU places each tile's
        // corners on its own. Where the layer sits on a half device pixel (at
        // 175 %, every scroll position of 2 mod 4 CSS pixels) shared edges pass
        // through pixel centres, and rounding could leave such a row of pixels
        // to neither tile: a white line across a dark page until the next
        // scroll (#227; 17 of 40 such positions on the laptop). An edge inside
        // the layer that lands within a 16th of a pixel of pixel centres is
        // drawn a 64th of a pixel further, so one of the two tiles always
        // holds the row; drawn twice, opaque pixels stay as they were. Other
        // edges, and tiles that aren't opaque, are drawn exactly as before.
        // SUMMIT_TILE_OVERLAP=0 draws tiles edge to edge.
        static const bool overlapsTiles = [] {
            const char* value = getenv("SUMMIT_TILE_OVERLAP");
            return !value || strcmp(value, "0");
        }();
        if (overlapsTiles && allEdgesExposed == TextureMapper::AllEdgesExposed::No && tile.texture().isOpaque()
            && !tile.texture().filterOperation() && cullsTiles && !adjustedTransform.b() && !adjustedTransform.c()
            && adjustedTransform.a() && adjustedTransform.d()) {
            const double a = adjustedTransform.a(), d = adjustedTransform.d();
            const float overlapX = 1 / (64 * std::abs(a));
            const float overlapY = 1 / (64 * std::abs(d));
            // Whether a layer coordinate lands within a 16th of a pixel of
            // pixel centres in the target.
            auto onPixelCentres = [](double target) {
                const double fraction = target - std::floor(target);
                return std::abs(fraction - 0.5) < 1.0 / 16;
            };
            const double e = adjustedTransform.e(), f = adjustedTransform.f();
            FloatRect drawn = tile.rect();
            if (drawn.x() > layerRect.x() && onPixelCentres(a * drawn.x() + e))
                drawn.shiftXEdgeTo(drawn.x() - overlapX);
            if (drawn.maxX() < layerRect.maxX() && onPixelCentres(a * drawn.maxX() + e))
                drawn.shiftMaxXEdgeTo(drawn.maxX() + overlapX);
            if (drawn.y() > layerRect.y() && onPixelCentres(d * drawn.y() + f))
                drawn.shiftYEdgeTo(drawn.y() - overlapY);
            if (drawn.maxY() < layerRect.maxY() && onPixelCentres(d * drawn.maxY() + f))
                drawn.shiftMaxYEdgeTo(drawn.maxY() + overlapY);
            if (drawn != tile.rect()) {
                textureMapper.drawTexture(tile.texture(), drawn, adjustedTransform, opacity, allEdgesExposed);
                continue;
            }
        }
#endif
        textureMapper.drawTexture(tile.texture(), tile.rect(), adjustedTransform, opacity, allEdgesExposed);
    }
}

#if USE(SUMMIT)
bool CoordinatedBackingStore::isCompleteHaiku() const
{
    if (m_hasPendingTileUpdates || m_hasDeferredTiles)
        return false;
    for (const auto& tile : m_tiles.values()) {
        if (!tile.canBePainted() || tile.hasPendingUpdates())
            return false;
    }
    return true;
}

// The opaque tiles that paintToTextureMapper() would draw: tiles with an
// opaque texture (a layer whose contents are opaque) that can be painted.
// A tile it would leave out because something hides it is hidden by
// something drawn later, so it still counts.
void CoordinatedBackingStore::appendOpaqueRectsHaiku(const FloatRect& targetRect, const TransformationMatrix& transform, Vector<FloatRect>& rects) const
{
    if (m_tiles.isEmpty() || m_size.isZero())
        return;
    FloatRect layerRect = { { }, m_size };
    TransformationMatrix adjustedTransform = transform * TransformationMatrix::rectToRect(layerRect, targetRect);
    if (!adjustedTransform.isAffine() || adjustedTransform.b() || adjustedTransform.c())
        return;
    for (const auto& tile : m_tiles.values()) {
        if (!tile.canBePainted() || !tile.texture().isOpaque() || tile.texture().filterOperation())
            continue;
        rects.append(adjustedTransform.mapRect(tile.rect()));
    }
}

bool CoordinatedBackingStore::coversOpaquelyHaiku(TextureMapper& textureMapper, const FloatRect& targetRect, const TransformationMatrix& transform, float opacity) const
{
    if (m_tiles.isEmpty() || m_size.isZero() || opacity < 1)
        return false;
    FloatRect layerRect = { { }, m_size };
    TransformationMatrix adjustedTransform = transform * TransformationMatrix::rectToRect(layerRect, targetRect);
    // Only where rectangles stay rectangles.
    if (!adjustedTransform.isAffine() || adjustedTransform.b() || adjustedTransform.c())
        return false;
    auto inverse = adjustedTransform.inverse();
    if (!inverse)
        return false;

    // In the target's pixels, each of which a draw covers when it holds the
    // pixel's center: tiles next to each other share their edge, so rounding
    // it gives both the same pixel column. In the tiles' own coordinates
    // (292.57 pixels at 175 %), the whole pixels inside each tile left a
    // column between every two uncovered, the page's background color was
    // drawn under its opaque tiles in every frame (1.85 megapixels at the
    // laptop's full screen). SUMMIT_TILE_COVER_IN_TARGET=0 tests in the tiles'
    // coordinates.
    static const bool inTarget = [] {
        const char* value = getenv("SUMMIT_TILE_COVER_IN_TARGET");
        return !value || strcmp(value, "0");
    }();
    if (inTarget) {
        auto pixels = [](const FloatRect& rect) {
            int left = std::round(rect.x());
            int top = std::round(rect.y());
            int right = std::round(rect.maxX());
            int bottom = std::round(rect.maxY());
            return IntRect(left, top, std::max(0, right - left), std::max(0, bottom - top));
        };
        IntRect shownPixels = pixels(intersection(FloatRect(textureMapper.clipBounds()), adjustedTransform.mapRect(layerRect)));
        if (shownPixels.isEmpty())
            return true;
        Region uncoveredPixels(shownPixels);
        for (const auto& tile : m_tiles.values()) {
            if (!tile.canBePainted() || !tile.texture().isOpaque())
                continue;
            auto tilePixels = pixels(adjustedTransform.mapRect(tile.rect()));
            if (tilePixels.isEmpty())
                continue;
            uncoveredPixels.subtract(tilePixels);
            if (uncoveredPixels.isEmpty())
                return true;
        }
        return false;
    }

    // What the clip shows of the layer, in the tiles' coordinates.
    FloatRect shown = inverse->mapRect(FloatRect(textureMapper.clipBounds()));
    shown.intersect(layerRect);
    if (shown.isEmpty())
        return true;
    Region uncovered(enclosingIntRect(shown));
    for (const auto& tile : m_tiles.values()) {
        if (!tile.canBePainted() || !tile.texture().isOpaque())
            continue;
        // The whole pixels inside the tile.
        const auto& rect = tile.rect();
        int left = std::ceil(rect.x());
        int top = std::ceil(rect.y());
        int right = std::floor(rect.maxX());
        int bottom = std::floor(rect.maxY());
        if (right <= left || bottom <= top)
            continue;
        uncovered.subtract(IntRect(left, top, right - left, bottom - top));
        if (uncovered.isEmpty())
            return true;
    }
    return false;
}
#endif

void CoordinatedBackingStore::drawBorder(TextureMapper& textureMapper, const Color& borderColor, float borderWidth, const FloatRect& targetRect, const TransformationMatrix& transform)
{
    ASSERT(!m_size.isZero());
    FloatRect layerRect = { { }, m_size };
    TransformationMatrix adjustedTransform = transform * TransformationMatrix::rectToRect(layerRect, targetRect);
    for (const auto& tile : m_tiles.values())
        textureMapper.drawBorder(borderColor, borderWidth, tile.rect(), adjustedTransform);
}

void CoordinatedBackingStore::drawRepaintCounter(TextureMapper& textureMapper, int repaintCount, const Color& borderColor, const FloatRect& targetRect, const TransformationMatrix& transform)
{
    ASSERT(!m_size.isZero());
    FloatRect layerRect = { { }, m_size };
    TransformationMatrix adjustedTransform = transform * TransformationMatrix::rectToRect(layerRect, targetRect);
    for (const auto& tile : m_tiles.values())
        textureMapper.drawNumber(repaintCount, borderColor, tile.rect().location(), adjustedTransform);
}

} // namespace WebCore

#endif // USE(COORDINATED_GRAPHICS) && USE(TEXTURE_MAPPER)
