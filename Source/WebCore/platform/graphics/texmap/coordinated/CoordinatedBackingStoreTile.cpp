/*
 * Copyright (C) 2012 Nokia Corporation and/or its subsidiary(-ies)
 * Copyright (C) 2025 Igalia S.L.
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
#include "CoordinatedBackingStoreTile.h"

#if USE(COORDINATED_GRAPHICS) && USE(TEXTURE_MAPPER)
#include "BitmapTexturePool.h"
#include "CoordinatedTileBuffer.h"
#include "GraphicsLayer.h"
#include <wtf/MallocSpan.h>
#include <wtf/SystemTracing.h>

#if USE(SKIA)
#include "BitmapTexture.h"
#include "SkiaPaintingEngine.h"
#endif

#if PLATFORM(HAIKU)
#include <OS.h>
#endif

namespace WebCore {

#if USE(SUMMIT)
static thread_local bool s_countsUpdates;
static thread_local CoordinatedBackingStoreTile::UpdateStatsHaiku s_updateStats;

void CoordinatedBackingStoreTile::setCountsUpdatesHaiku(bool counts)
{
    s_countsUpdates = counts;
}

auto CoordinatedBackingStoreTile::takeUpdateStatsHaiku() -> UpdateStatsHaiku
{
    return std::exchange(s_updateStats, { });
}

FloatRect CoordinatedBackingStoreTile::rectAfterPendingUpdates() const
{
    if (m_updates.isEmpty())
        return m_rect;
    FloatRect rect(m_updates.last().tileRect);
    rect.scale(1. / m_scale);
    return rect;
}
#endif

CoordinatedBackingStoreTile::CoordinatedBackingStoreTile(float scale)
    : m_scale(scale)
{
}

CoordinatedBackingStoreTile::~CoordinatedBackingStoreTile() = default;

void CoordinatedBackingStoreTile::addUpdate(Update&& update)
{
#if USE(SUMMIT)
    // An update the new one paints over shows nothing once both are
    // applied. A tile out of view keeps its updates until every one is
    // painted (CoordinatedBackingStore::processPendingUpdates()), and one
    // repainted in every frame kept all of them: a buffer each, about a
    // megabyte, without end (virtualhifi.com, 1 GB a second).
    m_updates.removeAllMatching([&](const Update& earlier) {
        return earlier.tileRect == update.tileRect && update.sourceRect.contains(earlier.sourceRect);
    });
#endif
    m_updates.append(WTF::move(update));
}

void CoordinatedBackingStoreTile::ensureTexture(const IntSize& size, CoordinatedTileBuffer& buffer)
{
    OptionSet<BitmapTexture::Flags> flags;
    if (buffer.supportsAlpha())
        flags.add(BitmapTexture::Flags::SupportsAlpha);

#if USE(SKIA) && USE(GBM)
    if (SkiaPaintingEngine::shouldUseLinearTileTextures()) {
        flags.add(BitmapTexture::Flags::BackedByDMABuf);
        flags.add(BitmapTexture::Flags::ForceLinearBuffer);
    } else if (SkiaPaintingEngine::shouldUseVivanteSuperTiledTileTextures()) {
        flags.add(BitmapTexture::Flags::BackedByDMABuf);
        flags.add(BitmapTexture::Flags::ForceVivanteSuperTiledBuffer);
    }
#endif

    WTFBeginSignpost(this, AcquireTexture);
#if USE(SUMMIT)
    // A tile at a layer's right or bottom edge is as large as what is left
    // of the layer there, so it changes size with the layer. Its texture
    // may be larger than the tile (on a grid); TextureMapper::drawTexture()
    // and drawTextureFragment() sample only the tile's part of it, and the
    // texel past the tile's edge (see processPendingUpdates()).
    if (!m_texture)
        m_texture = BitmapTexturePool::singleton().acquireBucketedTextureHaiku(size, flags);
    else if (buffer.supportsAlpha() == m_texture->isOpaque())
        m_texture->resetWithinAllocationHaiku(size, flags);
#else
    if (!m_texture)
        m_texture = BitmapTexturePool::singleton().acquireTexture(size, flags);
    else if (buffer.supportsAlpha() == m_texture->isOpaque())
        m_texture->reset(size, flags);
#endif
    WTFEndSignpost(this, AcquireTexture);
}

#if USE(SUMMIT)
bool CoordinatedBackingStoreTile::pendingUpdatesArePainted() const
{
    for (auto& update : m_updates) {
        auto state = update.buffer->paintingState();
        if (state != CoordinatedTileBuffer::PaintingState::Complete && state != CoordinatedTileBuffer::PaintingState::Cancelled)
            return false;
    }
    return true;
}
#endif

void CoordinatedBackingStoreTile::processPendingUpdates()
{
    auto updates = WTF::move(m_updates);
    auto updatesCount = updates.size();
    if (!updatesCount)
        return;

    WTFBeginSignpost(this, CoordinatedSwapBuffers, "%zu updates", updatesCount);
    for (unsigned updateIndex = 0; updateIndex < updatesCount; ++updateIndex) {
        auto& update = updates[updateIndex];

        WTFBeginSignpost(this, CoordinatedSwapBuffer, "%u/%zu, rect %ix%i+%i+%i", updateIndex + 1, updatesCount, update.tileRect.x(), update.tileRect.y(), update.tileRect.width(), update.tileRect.height());

#if PLATFORM(HAIKU)
        const bigtime_t waitStartedAt = s_countsUpdates ? system_time() : 0;
#endif
        // The TextureMapper compositor's tiles are painted at distance 0, so this waits for them.
        update.buffer->waitUntilPaintingFinished();
#if PLATFORM(HAIKU)
        const bigtime_t paintedAt = s_countsUpdates ? system_time() : 0;
#endif

        FloatRect unscaledTileRect(update.tileRect);
        unscaledTileRect.scale(1. / m_scale);

#if USE(SKIA)
        if (update.buffer->isBackedByOpenGL()) {
            WTFBeginSignpost(this, CopyTextureGPUToGPU);
            auto& buffer = static_cast<CoordinatedAcceleratedTileBuffer&>(update.buffer.get());

            if (RefPtr texture = buffer.takeTexture()) {
                if (unscaledTileRect != m_rect) {
                    m_rect = unscaledTileRect;
                    m_texture = nullptr;
#if USE(SUMMIT)
                    m_isTransparent = false;
#endif
                }

                // Fast path: whole tile content changed -- take ownership of the incoming texture, replacing the existing tile buffer (avoiding texture copies).
                if (update.sourceRect.size() == update.tileRect.size()) {
                    ASSERT(update.sourceRect.location().isZero());
                    if (m_texture)
                        m_texture->swapTexture(Ref { *texture });
                    else
                        m_texture = WTF::move(texture);
                } else {
                    ensureTexture(update.tileRect.size(), buffer);
                    m_texture->copyFromExternalTexture(texture->id(), update.sourceRect, toIntSize(update.bufferOffset));
                }
            }

            WTFEndSignpost(this, CopyTextureGPUToGPU);
            WTFEndSignpost(this, CoordinatedSwapBuffer);
            continue;
        }
#endif
        auto& buffer = static_cast<CoordinatedUnacceleratedTileBuffer&>(update.buffer.get());
        auto data = buffer.takeData();
        if (!data.isEmpty()) {
            if (unscaledTileRect != m_rect) {
                m_rect = unscaledTileRect;
                m_texture = nullptr;
#if USE(SUMMIT)
                m_isTransparent = false;
#endif
            }
#if USE(SUMMIT)
            const bool hadTexture = !!m_texture;
            const bool coversTile = update.sourceRect.location().isZero() && update.sourceRect.size() == update.tileRect.size();
            if (buffer.isTransparent() && (coversTile || m_isTransparent)) {
                // Nothing to show: no texture, and nothing drawn for the tile.
                m_texture = nullptr;
                m_isTransparent = true;
                if (s_countsUpdates)
                    ++s_updateStats.transparentTiles;
                WTFEndSignpost(this, CoordinatedSwapBuffer);
                continue;
            }
            if (m_isTransparent && !coversTile) {
                // Part of a tile that had nothing is painted: the rest of its
                // new texture, which may have been another tile's, is cleared.
                ensureTexture(update.tileRect.size(), buffer);
                // All of its storage, which may be larger than the tile.
                auto storage = m_texture->allocatedSize();
                auto nothing = MallocSpan<unsigned char>::zeroedMalloc(static_cast<size_t>(storage.width()) * storage.height() * 4);
                m_texture->updateContents(nothing.span().data(), IntRect({ }, storage), { }, storage.width() * 4, update.buffer->pixelFormat());
            }
            m_isTransparent = false;
#endif

            ensureTexture(update.tileRect.size(), buffer);
#if PLATFORM(HAIKU)
            const bigtime_t texturedAt = s_countsUpdates ? system_time() : 0;
#endif

            WTFBeginSignpost(this, CopyTextureCPUToGPU);
            ASSERT(!update.buffer->isBackedByOpenGL());
            m_texture->updateContents(data.span().data(), update.sourceRect, update.bufferOffset, buffer.stride(), update.buffer->pixelFormat());
#if USE(SUMMIT)
            // A texture larger than the tile gets the tile's last column and row
            // once more just past them. Drawn at a fraction of a pixel (or
            // scaled), bilinear filtering reads up to one texel past the tile's
            // edge, which a texture of the tile's size clamps to the edge texel;
            // this gives the same pixels without clamping in the shader (whose
            // clamp runs at medium precision: text came out shifted by a
            // fraction of a pixel on the laptop's GPU).
            {
                const auto size = m_texture->size();
                const auto storage = m_texture->allocatedSize();
                const auto& rect = update.sourceRect;
                const IntPoint offset = update.bufferOffset;
                const bool right = storage.width() > size.width() && rect.maxX() == size.width();
                const bool bottom = storage.height() > size.height() && rect.maxY() == size.height();
                if (right)
                    m_texture->updateContents(data.span().data(), IntRect(size.width(), rect.y(), 1, rect.height()), offset + IntSize(rect.width() - 1, 0), buffer.stride(), update.buffer->pixelFormat());
                if (bottom)
                    m_texture->updateContents(data.span().data(), IntRect(rect.x(), size.height(), rect.width(), 1), offset + IntSize(0, rect.height() - 1), buffer.stride(), update.buffer->pixelFormat());
                if (right && bottom)
                    m_texture->updateContents(data.span().data(), IntRect(size.width(), size.height(), 1, 1), offset + IntSize(rect.width() - 1, rect.height() - 1), buffer.stride(), update.buffer->pixelFormat());
            }
#endif
            WTFEndSignpost(this, CopyTextureCPUToGPU);
#if PLATFORM(HAIKU)
            if (s_countsUpdates) {
                ++s_updateStats.tiles;
                if (!hadTexture)
                    ++s_updateStats.newTextures;
                s_updateStats.megapixels += update.sourceRect.width() * double(update.sourceRect.height()) / 1e6;
                s_updateStats.paintWaitMs += (paintedAt - waitStartedAt) / 1000.0;
                s_updateStats.textureMs += (texturedAt - paintedAt) / 1000.0;
                s_updateStats.uploadMs += (system_time() - texturedAt) / 1000.0;
            }
#endif
        }
        WTFEndSignpost(this, CoordinatedSwapBuffer);
    }
    WTFEndSignpost(this, CoordinatedSwapBuffers);
}

} // namespace WebCore

#endif // USE(COORDINATED_GRAPHICS) && USE(TEXTURE_MAPPER)
