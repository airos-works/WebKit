/*
 Copyright (C) 2010 Nokia Corporation and/or its subsidiary(-ies)
 Copyright (C) 2022 Sony Interactive Entertainment Inc.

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
#include "TextureMapperLayer.h"

#if USE(SUMMIT)
#include "FilterOperation.h"
#include <algorithm>
#include <cmath>
#endif

#if USE(SUMMIT)
#include <cstdlib>
#include <cstring>
#endif

#include "BitmapTexturePool.h"
#include "ClipPath.h"
#include "FloatQuad.h"
#include "Region.h"
#include "TextureMapper.h"
#include "TextureMapperLayer3DRenderingContext.h"
#include <wtf/MathExtras.h>
#include <wtf/Scope.h>
#include <wtf/SetForScope.h>
#include <wtf/TZoneMallocInlines.h>

#if PLATFORM(HAIKU)
#include <OS.h>
#include <cstdio>
#include <cstdlib>
#endif

#if USE(COORDINATED_GRAPHICS)
#include "CoordinatedAnimatedBackingStoreClient.h"
#endif

namespace WebCore {

#if USE(SUMMIT)
static bool traceLayerPaint()
{
    static bool enabled = [] {
        const char* value = std::getenv("SUMMIT_LAYER_PAINT_TRACE");
        return value && value[0] == '1' && !value[1];
    }();
    return enabled;
}

// Occlusion: opaque contents drawn straight into the target (a video, an
// opaque solid color) hide what was painted under them, and on GPUs that pay
// per pixel (the Cubie A7S's PowerVR) a playing full-window video drew every
// tile of the page under it again with each frame. Before a composition is
// painted, collectOccludersHaiku() notes where such contents go and when in
// the paint order; while it is painted, tiles they cover entirely are left
// out (CoordinatedBackingStore). SUMMIT_OCCLUSION=0 turns this off.
//
// Opaque layers occlude too: a layer's opaque tiles and its opaque
// background color hide the tiles, background colors and contents of the
// layers painted before them, and a layer drawn through an intermediate
// surface (a filter, a mask, group opacity, a backdrop filter) is left out
// with all it contains when what is drawn after it covers all of that
// surface. Each composition works this out anew, so layers that move,
// animate or scroll occlude where they are in it; only what is drawn into
// the target is left out (tiles are still painted and uploaded), so what a
// layer uncovers later is drawn from the tiles it has. Only layers drawn
// straight into the target with an axis-aligned transform and clips occlude.
// SUMMIT_OPAQUE_OCCLUSION=0 keeps to the contents (videos, solid colors)
// hiding tiles.
//
// Paint stages: a layer draws its background color and tiles (stage
// 2 * order) before its contents (2 * order + 1), and a layer drawn through
// a surface draws it at 2 * order + 1; something hides a draw only when it
// is drawn in a later stage.
namespace {
struct OccluderHaiku {
    unsigned stage;
    IntRect pixels;
};
}
static thread_local Vector<OccluderHaiku, 4> s_occludersHaiku;
// The paint order of the layer whose own contents are being painted.
static thread_local unsigned s_paintOrderHaiku;
// The texture mapper and the surface the composition draws into. Layers are
// also painted into intermediate surfaces (a backdrop filter paints what is
// behind it once more), where the occluders' places mean nothing.
static thread_local TextureMapper* s_textureMapperHaiku;
static thread_local BitmapTexture* s_targetSurfaceHaiku;

// A name for a layer in SUMMIT_DRAW_TRACE (layers of the compositor's scene
// have no id of their own).
static unsigned traceIdHaiku(const void* layer)
{
    return static_cast<unsigned>((reinterpret_cast<uintptr_t>(layer) >> 4) & 0xffffff);
}

static bool occlusionEnabledHaiku()
{
    static const bool enabled = [] {
        const char* value = std::getenv("SUMMIT_OCCLUSION");
        return !value || std::strcmp(value, "0");
    }();
    return enabled;
}

static bool layerOcclusionEnabledHaiku()
{
    static const bool enabled = [] {
        const char* value = std::getenv("SUMMIT_OPAQUE_OCCLUSION");
        return !value || std::strcmp(value, "0");
    }();
    return enabled;
}

// The pixels whose centers a rectangle in the target holds, which are those a
// draw of it writes (tiles side by side at a fractional scale share their
// edge, and both put the same pixel column in one of them). A hundredth of
// a pixel decides for the occluder where a center falls on an edge: an
// occluder holds the pixels it surely writes, a draw those it may write.
static IntRect pixelsOfHaiku(const FloatRect& rect, bool occluder)
{
    if (!std::isfinite(rect.x()) || !std::isfinite(rect.y()) || !std::isfinite(rect.maxX()) || !std::isfinite(rect.maxY()))
        return { };
    const float margin = occluder ? 0.01f : -0.01f;
    auto first = [&](float edge) {
        return static_cast<int>(std::clamp(std::ceil(edge - 0.5f + margin), -1e8f, 1e8f));
    };
    auto end = [&](float edge) {
        return static_cast<int>(std::clamp(std::ceil(edge - 0.5f - margin), -1e8f, 1e8f));
    };
    int left = first(rect.x());
    int top = first(rect.y());
    int right = end(rect.maxX());
    int bottom = end(rect.maxY());
    return IntRect(left, top, std::max(0, right - left), std::max(0, bottom - top));
}

static void addOccluderHaiku(unsigned stage, const FloatRect& rect)
{
    auto pixels = pixelsOfHaiku(rect, true);
    if (!pixels.isEmpty())
        s_occludersHaiku.append({ stage, pixels });
}

// Whether what is drawn at stage into rect (in the target's pixels) is
// hidden by what is drawn later, by one occluder or by several together.
static bool isOccludedAtStageHaiku(const FloatRect& rect, unsigned stage)
{
    if (s_occludersHaiku.isEmpty() || rect.isEmpty())
        return false;
    if (s_textureMapperHaiku && s_textureMapperHaiku->currentSurface() != s_targetSurfaceHaiku)
        return false;
    auto pixels = pixelsOfHaiku(rect, false);
    if (pixels.isEmpty())
        return false;
    Vector<IntRect, 8> parts;
    for (auto& occluder : s_occludersHaiku) {
        if (occluder.stage <= stage || !occluder.pixels.intersects(pixels))
            continue;
        if (occluder.pixels.contains(pixels))
            return true;
        parts.append(occluder.pixels);
    }
    // Many small ones together (the tiles of a layer) seldom cover what one
    // of them does not; the region costs more than it saves past a few dozen.
    if (parts.size() < 2 || parts.size() > 64)
        return false;
    Region uncovered(pixels);
    for (auto& part : parts) {
        uncovered.subtract(part);
        if (uncovered.isEmpty())
            return true;
    }
    return false;
}

// Compositions, for the backdrop cache: their number, and the last one whose
// damage is not known (collectDamage() did not run, or a late upload made it
// the whole frame).
static thread_local uint64_t s_frameSerialHaiku;
static thread_local uint64_t s_lastUnknownFrameHaiku;
// The serial when paint() was last called: a composition painted without its
// damage noted counts as one whose damage is not known.
static thread_local uint64_t s_frameSerialAtPaintHaiku;
// While collectDamage() runs: the frame's damage so far, and the backdrop
// layers whose cache it checked.
static thread_local Damage* s_frameDamageHaiku;
// The area collectDamage() clips damage to (the view): changes outside it
// are not seen.
static thread_local IntRect s_damageBoundsHaiku;
static thread_local Vector<TextureMapperLayer*, 4> s_checkedBackdropsHaiku;

void TextureMapperLayer::noteFrameDamageHaiku(const Damage* damage)
{
    ++s_frameSerialHaiku;
    if (!damage || damage->mode() == Damage::Mode::Full)
        s_lastUnknownFrameHaiku = s_frameSerialHaiku;
}

static bool damageReachesHaiku(const Damage* damage, const IntRect& area)
{
    if (!damage)
        return false;
    if (damage->mode() == Damage::Mode::Full)
        return !damage->isEmpty();
    for (const auto& rect : *damage) {
        if (rect.intersects(area))
            return true;
    }
    return false;
}

// A backdrop filter blurs what lies under it, which the composition paints
// once more into a surface for it, in every composition that draws it.
// When nothing under it changed and the filter, its layer and where it is
// are the same, the result of the last time is drawn again. What changed
// under it is the damage of the layers painted before its layer: damage is
// collected in paint order, so when collectDamage() reaches the layer, the
// frame's damage so far is that (checkBackdropCacheHaiku()); what it adds
// at the end, for no layer in particular, counts too. A composition that
// does not check the cache, or whose damage is not known, drops it.
// SUMMIT_BACKDROP_CACHE=0 turns this off.
struct TextureMapperLayer::BackdropCacheHaiku {
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(BackdropCacheHaiku);
public:
    RefPtr<BitmapTexture> texture;
    IntRect rect;
    TransformationMatrix transform;
    FloatSize size;
    FilterOperations filters;
    // Made in this composition, and checked against the damage of each one
    // after it up to this one.
    uint64_t createdSerial { 0 };
    uint64_t checkedThrough { 0 };
    // A rounded backdrop has a mask layer, which paintIntoSurface() applies.
    TextureMapperBackingStore* maskBackingStore { nullptr };
    uint64_t maskVersion { 0 };
    TransformationMatrix maskTransform;
    FloatSize maskSize;
};

// Called by collectDamageRecursive() for the layer this backdrop belongs to,
// before that layer's own damage: damage is the frame's (or, under a filter
// layer, its subtree's) so far.
void TextureMapperLayer::checkBackdropCacheHaiku(const Damage& damage)
{
    auto& cache = m_backdropCacheHaiku;
    if (!cache)
        return;
    const uint64_t current = s_frameSerialHaiku + 1;
    if ((cache->checkedThrough != current && cache->checkedThrough + 1 != current)
        || damageReachesHaiku(s_frameDamageHaiku, cache->rect) || (&damage != s_frameDamageHaiku && damageReachesHaiku(&damage, cache->rect))) {
        cache = nullptr;
        return;
    }
    if (cache->checkedThrough != current) {
        cache->checkedThrough = current;
        s_checkedBackdropsHaiku.append(this);
    }
}

// A texture upload in the middle of a composition, after its first draws,
// waited for the GPU to finish all of them with zink on the Cubie A7S's
// PowerVR: Reddit's scrollbar, a 21x913 picture painted anew for each
// scrolled frame and uploaded when it was drawn, held those frames 100-230 ms.
// Tiles are uploaded before the composition starts; so is this now.
void TextureMapperLayer::prepareContentsHaiku()
{
    if (!isVisible())
        return;
    if (m_contentsLayer && m_state.visible && m_state.contentsVisible && !(m_state.solidColor.isValid() && m_state.solidColor.isVisible()))
        m_contentsLayer->prepareForPaintingHaiku();
    for (auto* child : m_children)
        child->prepareContentsHaiku();
    if (auto* mask = m_state.maskLayer.get())
        mask->prepareContentsHaiku();
    if (auto* replica = m_state.replicaLayer.get())
        replica->prepareContentsHaiku();
}

// A filtered layer that only moves: what its filters made is kept and drawn
// again where the layer now is, rather than made again. Reddit puts a
// blurred copy of each picture behind it, and every scrolled frame blurred
// them all again through nine surfaces, each a render pass of its own on the
// Cubie A7S's PowerVR. SUMMIT_FILTER_CACHE=0 turns this off.
struct TextureMapperLayer::FilterCacheHaiku {
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(FilterCacheHaiku);
public:
    RefPtr<BitmapTexture> texture;
    IntRect rect;
    double translateX { 0 };
    double translateY { 0 };
    double scaleX { 0 };
    double scaleY { 0 };
    TextureMapperBackingStore* backingStore { nullptr };
    uint64_t backingVersion { 0 };
    TextureMapperPlatformLayer* contents { nullptr };
    FloatSize size;
    FilterOperations filters;
    Color solidColor;
    Color backgroundColor;
    FloatRect contentsRect;
    FloatRoundedRect contentsClippingRect;
};

// A regular layer with nothing in it draws nothing, whatever its filters,
// mask or replica would do. A backdrop layer samples earlier content instead
// of owning a backing store, so it must still paint. YouTube's watch page has
// an empty blurred layer the size
// of its player, and on the Cubie A7S each video frame ran it through eight
// surfaces and two blur passes.
bool TextureMapperLayer::drawsNothingHaiku() const
{
    return !m_isBackdrop && m_children.isEmpty() && !m_backingStore && !m_contentsLayer && !hasBackdrop() && !isFlattened()
        && !(m_state.backgroundColor.isValid() && m_state.backgroundColor.isVisible())
        && !(m_state.solidColor.isValid() && m_state.solidColor.isVisible());
}

// For the tiles and background color of the layer being painted.
bool TextureMapperLayer::isOccludedHaiku(const FloatRect& rect)
{
    if (!s_paintOrderHaiku)
        return false;
    return isOccludedAtStageHaiku(rect, 2 * s_paintOrderHaiku);
}

// A structural layer (GraphicsLayer::Type::Structural, which preserves 3D
// unless told otherwise) that only places one flat child: WebKit wraps every
// fixed and sticky element's layer in one (RenderLayerBacking's viewport
// anchor layer). Its 3D rendering context then paints that child, with its
// own paintRecursive() and the same options, and nothing else, so for
// occlusion it is a plain 2D parent. Without this, nothing fixed or sticky
// occluded or was left out.
bool TextureMapperLayer::isFlatWrapperHaiku() const
{
    // An empty one (the viewport anchor is), whose 3D context then has
    // nothing to split or reorder the child against.
    if (!layerOcclusionEnabledHaiku() || !preserves3D() || !m_state.size.isEmpty() || m_children.size() != 1 || m_children[0]->preserves3D()
        || m_children[0]->isFlattened() || isFlattened())
        return false;
    if (m_backingStore || m_contentsLayer || m_state.backgroundColor.isValid() || (m_state.solidColor.isValid() && m_state.solidColor.isVisible())
        || hasFilters() || hasMask() || m_state.replicaLayer || hasBackdrop() || m_currentOpacity < 1)
        return false;
    return m_layerTransforms.combined.isAffine() && m_children[0]->m_layerTransforms.combined.isAffine();
}

// Adds to bounds (in the target's pixels) a rectangle that holds all that
// this layer and its descendants draw, or says that it cannot.
bool TextureMapperLayer::addDrawnBoundsHaiku(FloatRect& bounds) const
{
    if (!isVisible())
        return true;
    if ((preserves3D() && !isFlatWrapperHaiku()) || isFlattened() || m_state.replicaLayer)
        return false;
    const auto& transform = m_layerTransforms.combined;
    if (!transform.isAffine())
        return false;
    FloatRect local = layerRect();
    if (m_contentsLayer || (m_state.solidColor.isValid() && m_state.solidColor.isVisible()))
        local.unite(m_state.contentsRect);
    if (m_state.backdropLayer)
        local.unite(m_state.backdropFiltersRect.rect());
    FloatRect drawn = transform.mapRect(local);
    if (!m_children.isEmpty()) {
        FloatRect children;
        for (auto* child : m_children) {
            if (!child->addDrawnBoundsHaiku(children))
                return false;
        }
        if (m_state.masksToBounds) {
            FloatRect clipRect = layerRect();
            clipRect.moveBy(m_state.boundsOrigin);
            children.intersect(transform.mapRect(clipRect));
        }
        drawn.unite(children);
    }
    // A filter reaches past what it filters, by its outsets in the layer's
    // own units.
    if (m_currentFilters.hasOutsets()) {
        auto outsets = m_currentFilters.outsets();
        float reach = std::max({ outsets.top(), outsets.right(), outsets.bottom(), outsets.left() });
        float scale = std::sqrt(std::max(transform.a() * transform.a() + transform.b() * transform.b(), transform.c() * transform.c() + transform.d() * transform.d()));
        drawn.inflate(reach * scale + 1);
    }
    bounds.unite(drawn);
    return true;
}

// What a rounded rectangle surely covers: the cross of its middle bands (a
// plain rectangle is its own). YouTube's player rounds its corners, so its
// video hid nothing under it.
static Vector<FloatRect, 2> innerRectsHaiku(const FloatRoundedRect& rounded)
{
    const auto& rect = rounded.rect();
    if (!rounded.hasNonZeroRadii())
        return { rect };
    const auto& radii = rounded.radii();
    float left = std::max(radii.topLeft().width(), radii.bottomLeft().width());
    float right = std::max(radii.topRight().width(), radii.bottomRight().width());
    float top = std::max(radii.topLeft().height(), radii.topRight().height());
    float bottom = std::max(radii.bottomLeft().height(), radii.bottomRight().height());
    Vector<FloatRect, 2> rects;
    FloatRect vertical(rect.x() + left, rect.y(), rect.width() - left - right, rect.height());
    FloatRect horizontal(rect.x(), rect.y() + top, rect.width(), rect.height() - top - bottom);
    if (!vertical.isEmpty())
        rects.append(vertical);
    if (!horizontal.isEmpty())
        rects.append(horizontal);
    return rects;
}

// The parts of each of clips inside one of rects (in the target's pixels),
// the largest few.
static Vector<FloatRect, 4> intersectClipsHaiku(const Vector<FloatRect, 4>& clips, const Vector<FloatRect, 2>& rects)
{
    Vector<FloatRect, 4> result;
    for (auto& clip : clips) {
        for (auto& rect : rects) {
            auto part = intersection(clip, rect);
            if (!part.isEmpty())
                result.append(part);
        }
    }
    if (result.size() > 4) {
        std::sort(result.begin(), result.end(), [](auto& a, auto& b) { return a.area() > b.area(); });
        result.shrink(4);
    }
    return result;
}

// Mirrors paintRecursive(): painted says the layer's own contents go straight
// into the target (no surface, filter, mask, replica, backdrop, 3D context or
// group opacity in the way), and canOcclude that nothing but clips, which
// cover all of the axis-aligned rectangles in the target's pixels, cuts them.
void TextureMapperLayer::collectOccludersHaiku(unsigned& order, const Vector<FloatRect, 4>& clips, bool painted, bool canOcclude)
{
    m_paintOrderHaiku = 0;
    m_surfaceOrderHaiku = 0;
    if (!isVisible())
        return;
    bool drawnIntoTarget = painted;
    const bool flat3D = preserves3D() && isFlatWrapperHaiku();
    painted = painted && (!preserves3D() || flat3D) && !isFlattened() && !shouldBlend() && !hasFilters() && !hasMask()
        && !m_state.replicaLayer && !hasBackdrop();
    canOcclude = canOcclude && painted && !clips.isEmpty();
    if (painted)
        m_paintOrderHaiku = ++order;
    else if (drawnIntoTarget && (!preserves3D() || flat3D) && !isFlattened() && layerOcclusionEnabledHaiku()) {
        // All of it is drawn into the target at once, from its surface
        // (paintRecursive() leaves it out when what comes later hides it).
        m_surfaceOrderHaiku = ++order;
    }
    const auto& transform = m_layerTransforms.combined;
    bool axisAligned = transform.isAffine() && !transform.b() && !transform.c();
    const size_t occludersBefore = s_occludersHaiku.size();
    if (canOcclude && axisAligned && m_state.visible && m_state.contentsVisible && !layerRect().isEmpty()) {
        if (layerOcclusionEnabledHaiku()) {
            // Stage 2 * order: paintSelf() draws an opaque background color
            // over all of the layer (where its tiles do not hide it all; under
            // them, the tiles and the color together are opaque), or else its
            // opaque tiles.
            auto addLayerRect = [&](const FloatRect& layerPart) {
                auto inTarget = transform.mapRect(layerPart);
                for (auto& clip : clips)
                    addOccluderHaiku(2 * m_paintOrderHaiku, intersection(inTarget, clip));
            };
            if (m_state.backgroundColor.isValid() && m_state.backgroundColor.isOpaque())
                addLayerRect(layerRect());
            else if (m_backingStore) {
                Vector<FloatRect> tiles;
                m_backingStore->appendOpaqueRectsHaiku(layerRect(), transform, tiles);
                for (auto& tile : tiles) {
                    for (auto& clip : clips)
                        addOccluderHaiku(2 * m_paintOrderHaiku, intersection(tile, clip));
                }
            }
        }
        bool opaque = false;
        if (m_state.solidColor.isValid() && m_state.solidColor.isVisible())
            opaque = m_state.solidColor.isOpaque();
        else if (m_contentsLayer && m_state.contentsTileSize.isEmpty())
            opaque = m_contentsLayer->coversTargetOpaquelyHaiku();
        if (opaque) {
            // paintSelf() clips the contents to contentsClippingRect.
            for (auto inner : innerRectsHaiku(m_state.contentsClippingRect)) {
                inner.intersect(m_state.contentsRect);
                inner = transform.mapRect(inner);
                for (auto& clip : clips)
                    addOccluderHaiku(2 * m_paintOrderHaiku + 1, intersection(inner, clip));
            }
        }
    }

    if (TextureMapper::tracesDrawsHaiku()) {
        // SUMMIT_DRAW_TRACE: each layer's place in the occlusion.
        auto rect = transform.mapRect(layerRect());
        std::fprintf(stderr, "Summit draw trace: layer %u parent=%u order=%u surfaceOrder=%u rect=%.0f,%.0f %.0fx%.0f occluders=%zu canOcclude=%d axis=%d opacity=%.2f filters=%d mask=%d backdrop=%d isBackdrop=%d 3d=%d flat=%d backing=%d contents=%d solid=%d background=%d children=%zu clips=%zu masks=%d\n",
            traceIdHaiku(this), traceIdHaiku(m_parent), m_paintOrderHaiku, m_surfaceOrderHaiku, rect.x(), rect.y(), rect.width(), rect.height(),
            s_occludersHaiku.size() - occludersBefore, canOcclude, axisAligned, m_currentOpacity, hasFilters(), hasMask(), hasBackdrop(), m_isBackdrop,
            preserves3D(), isFlattened(), !!m_backingStore, !!m_contentsLayer, m_state.solidColor.isValid() && m_state.solidColor.isVisible(),
            m_state.backgroundColor.isValid() ? (m_state.backgroundColor.isOpaque() ? 2 : 1) : 0, m_children.size(), clips.size(), m_state.masksToBounds);
    }

    if (m_children.isEmpty())
        return;
    // As paintSelfAndChildren() clips the children.
    Vector<FloatRect, 4> childClips = clips;
    bool childrenCanOcclude = canOcclude;
    if ((m_state.masksToBounds || m_state.contentsRectClipsDescendants) && !m_state.preserves3D) {
        Vector<FloatRect, 2> clipRects;
        if (m_state.contentsRectClipsDescendants)
            clipRects = innerRectsHaiku(m_state.contentsClippingRect);
        else {
            FloatRect clipRect = layerRect();
            clipRect.moveBy(m_state.boundsOrigin);
            clipRects = { clipRect };
        }
        if (axisAligned) {
            for (auto& rect : clipRects)
                rect = transform.mapRect(rect);
            childClips = intersectClipsHaiku(childClips, clipRects);
        } else
            childrenCanOcclude = false;
    }
    for (auto* child : m_children)
        child->collectOccludersHaiku(order, childClips, painted, childrenCanOcclude);
}
#endif

WTF_MAKE_TZONE_ALLOCATED_IMPL(TextureMapperLayer);

static constexpr auto s_opacityVisibilityThreshold = 0.01;

class TextureMapperPaintOptions {
public:
    TextureMapperPaintOptions(TextureMapper& textureMapper)
        : textureMapper(textureMapper)
    { }

    TextureMapper& textureMapper;
    TransformationMatrix transform;
    RefPtr<BitmapTexture> surface;
    float opacity { 1 };
    IntSize offset;
    TextureMapperLayer* backdropLayer { nullptr };
    TextureMapperLayer* replicaLayer { nullptr };
#if USE(SUMMIT)
    bool reachedBackdropTarget { false };
    struct PaintedBackdropTile {
        Ref<BitmapTexture> texture;
        IntRect rect;
    };
    // These surfaces live for one paint traversal, including its backdrop replays.
    HashMap<const TextureMapperLayer*, Vector<PaintedBackdropTile, 1>> paintedBackdrops;
#endif
};

struct TextureMapperLayer::ComputeTransformData {
    double zNear { 0 };
    double zFar { 0 };

    void updateDepthRange(double z)
    {
        if (zNear < z)
            zNear = z;
        else if (zFar > z)
            zFar = z;
    }
};

class TextureMapperFlattenedLayer final {
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(TextureMapperFlattenedLayer);
public:
    explicit TextureMapperFlattenedLayer(const IntRect& rect, double zNear, double zFar)
        : m_rect(rect)
        , m_zNear(zNear)
        , m_zFar(zFar)
    { }

    IntRect layerRect() const { return m_rect; }

    bool needsUpdate() const { return m_needsUpdate; }

    void update(TextureMapperPaintOptions& options, NOESCAPE const std::function<void(TextureMapperPaintOptions&)>& paintFunction)
    {
        if (!m_needsUpdate)
            return;

        auto [prevZNear, prevZFar] =  options.textureMapper.depthRange();
        options.textureMapper.setDepthRange(m_zNear, m_zFar);

        m_textures.clear();

        auto maxTextureSize = options.textureMapper.maxTextureSize();
        forEachTile(maxTextureSize, [&](const IntRect& tileRect) {
            RefPtr<BitmapTexture> surface = BitmapTexturePool::singleton().acquireTexture(tileRect.size(), { BitmapTexture::Flags::SupportsAlpha });
            {
                SetForScope scopedSurface(options.surface, surface);
                SetForScope scopedOffset(options.offset, -toIntSize(tileRect.location()));
                SetForScope scopedOpacity(options.opacity, 1);

                options.textureMapper.bindSurface(options.surface.get());

                paintFunction(options);

                // If paintFunction applies filters to flattened surface then surface object might have
                // changed to new intermediate filter surface and it needs to be stored for painting.
                ASSERT(options.surface);
                surface = options.surface;
            }
            m_textures.append(WTF::move(surface));
        });

        options.textureMapper.bindSurface(options.surface.get());
        options.textureMapper.setDepthRange(prevZNear, prevZFar);

        m_needsUpdate = false;
    }

    void paintToTextureMapper(TextureMapper& textureMapper, const FloatRect& targetRect, TransformationMatrix& modelViewMatrix, float opacity)
    {
        auto maxTextureSize = textureMapper.maxTextureSize();
        auto allEdgesExposed = m_rect.width() <= maxTextureSize.width() && m_rect.height() <= maxTextureSize.height()
            ? TextureMapper::AllEdgesExposed::Yes
            : TextureMapper::AllEdgesExposed::No;
        TransformationMatrix adjustedTransform = modelViewMatrix * TransformationMatrix::rectToRect(m_rect, targetRect);

        size_t textureIndex = 0;
        forEachTile(maxTextureSize, [&](const IntRect& tileRect) {
            ASSERT(textureIndex < m_textures.size());
            textureMapper.drawTexture(*m_textures[textureIndex++], tileRect, adjustedTransform, opacity, allEdgesExposed);
        });
    }

private:
    void forEachTile(const IntSize& maxTextureSize, NOESCAPE const std::function<void(const IntRect&)>& tileAction)
    {
        for (int x = m_rect.x(); x < m_rect.maxX(); x += maxTextureSize.width()) {
            for (int y = m_rect.y(); y < m_rect.maxY(); y += maxTextureSize.height()) {
                IntRect tileRect({ x, y }, maxTextureSize);
                tileRect.intersect(m_rect);
                tileAction(tileRect);
            }
        }
    }

    IntRect m_rect;
    double m_zNear;
    double m_zFar;
    Vector<RefPtr<BitmapTexture>> m_textures;
    bool m_needsUpdate { true };
};

TextureMapperLayer::TextureMapperLayer() = default;

TextureMapperLayer::~TextureMapperLayer()
{
    for (auto* child : m_children)
        child->m_parent = nullptr;

    removeFromParent();
}

void TextureMapperLayer::processDescendantLayersFlatteningRequirements()
{
    // Traverse all children in depth first, post-order
    for (auto* child : m_children) {
        child->processDescendantLayersFlatteningRequirements();

        if (child->flattensAsLeafOf3DSceneOr3DPerspective())
            child->processFlatteningRequirements();
    }
}

void TextureMapperLayer::processFlatteningRequirements()
{
    m_flattenedLayer = nullptr;

    // Reset transformations as this layer is root 2D
    SetForScope scopedLocalTransform(m_layerTransforms.localTransform, TransformationMatrix::identity);
    m_layerTransforms.combined = { };
    m_layerTransforms.combinedForChildren = { };
#if USE(COORDINATED_GRAPHICS)
    SetForScope scopedFutureLocalTransform(m_layerTransforms.futureLocalTransform, TransformationMatrix::identity);
    m_layerTransforms.futureLocalTransform = { };
    m_layerTransforms.futureCombined = { };
    m_layerTransforms.futureCombinedForChildren = { };
#endif
    ComputeTransformData data;
    if (m_state.maskLayer)
        m_state.maskLayer->computeTransformsRecursive(data);
    if (m_state.replicaLayer)
        m_state.replicaLayer->computeTransformsRecursive(data);
    if (m_state.backdropLayer)
        m_state.backdropLayer->computeTransformsRecursive(data);
    for (auto* child : m_children)
        child->computeTransformsRecursive(data);

    Region layerRegion;
    computeFlattenedRegion(layerRegion, true);

    if (layerRegion.isEmpty())
        return;

    m_flattenedLayer = makeUnique<TextureMapperFlattenedLayer>(layerRegion.bounds(), data.zNear, data.zFar);
}

void TextureMapperLayer::computeFlattenedRegion(Region& region, bool layerIsFlatteningRoot) const
{
    auto rect = isFlattened() ? m_flattenedLayer->layerRect() : layerRect();

    bool shouldExpand = m_currentFilters.hasOutsets() && !m_state.masksToBounds && !m_state.maskLayer;
    if (shouldExpand && !layerIsFlatteningRoot) {
        auto outsets = m_currentFilters.outsets();
        rect.move(-outsets.left(), -outsets.top());
        rect.expand(outsets.left() + outsets.right(), outsets.top() + outsets.bottom());
    }

    region.unite(enclosingIntRect(m_layerTransforms.combined.mapRect(rect)));

    if (!m_state.masksToBounds && !m_state.maskLayer) {
        if (m_state.replicaLayer)
            region.unite(enclosingIntRect(m_state.replicaLayer->m_layerTransforms.combined.mapRect(m_state.replicaLayer->layerRect())));

        for (auto* child : m_children)
            child->computeFlattenedRegion(region, false);
    }

    if (shouldExpand && layerIsFlatteningRoot) {
        auto bounds = region.bounds();
        auto outsets = m_currentFilters.outsets();
        bounds.move(-outsets.left(), -outsets.top());
        bounds.expand(outsets.left() + outsets.right(), outsets.top() + outsets.bottom());
        region = bounds;
    }
}

void TextureMapperLayer::destroyFlattenedDescendantLayers()
{
    if (m_flattenedLayer)
        m_flattenedLayer = nullptr;

    for (auto* child : m_children)
        child->destroyFlattenedDescendantLayers();
}

void TextureMapperLayer::computeTransformsRecursive(ComputeTransformData& data)
{
    if (m_state.size.isEmpty() && m_state.masksToBounds)
        return;

    // Compute transforms recursively on the way down to leafs.
    {
        TransformationMatrix parentTransform;
        if (m_parent)
            parentTransform = m_parent->m_layerTransforms.combinedForChildren;
        else if (m_effectTarget)
            parentTransform = m_effectTarget->m_layerTransforms.combined;

        const float originX = m_state.anchorPoint.x() * m_state.size.width();
        const float originY = m_state.anchorPoint.y() * m_state.size.height();

#if ENABLE(DAMAGE_TRACKING)
        TransformationMatrix oldCombined = m_layerTransforms.combined;
#endif
        m_layerTransforms.combined = parentTransform;
        m_layerTransforms.combined
            .translate3d(originX + (m_state.pos.x() - m_state.boundsOrigin.x()), originY + (m_state.pos.y() - m_state.boundsOrigin.y()), m_state.anchorPoint.z())
            .multiply(m_layerTransforms.localTransform);

        m_layerTransforms.combinedForChildren = m_layerTransforms.combined;
        m_layerTransforms.combined.translate3d(-originX, -originY, -m_state.anchorPoint.z());

        if (m_isReplica)
            m_layerTransforms.combined.translate(-m_state.pos.x(), -m_state.pos.y());

        if (!m_state.preserves3D)
            m_layerTransforms.combinedForChildren.flatten();
        m_layerTransforms.combinedForChildren.multiply(m_state.childrenTransform);
        m_layerTransforms.combinedForChildren.translate3d(-originX, -originY, -m_state.anchorPoint.z());

#if USE(COORDINATED_GRAPHICS)
        // Compute transforms for the future as well.
        TransformationMatrix futureParentTransform;
        if (m_parent)
            futureParentTransform = m_parent->m_layerTransforms.futureCombinedForChildren;
        else if (m_effectTarget)
            futureParentTransform = m_effectTarget->m_layerTransforms.futureCombined;

        m_layerTransforms.futureCombined = futureParentTransform;
        m_layerTransforms.futureCombined
            .translate3d(originX + (m_state.pos.x() - m_state.boundsOrigin.x()), originY + (m_state.pos.y() - m_state.boundsOrigin.y()), m_state.anchorPoint.z())
            .multiply(m_layerTransforms.futureLocalTransform);

        m_layerTransforms.futureCombinedForChildren = m_layerTransforms.futureCombined;
        m_layerTransforms.futureCombined.translate3d(-originX, -originY, -m_state.anchorPoint.z());

        if (!m_state.preserves3D)
            m_layerTransforms.futureCombinedForChildren.flatten();
        m_layerTransforms.futureCombinedForChildren.multiply(m_state.childrenTransform);
        m_layerTransforms.futureCombinedForChildren.translate3d(-originX, -originY, -m_state.anchorPoint.z());
#endif

#if ENABLE(DAMAGE_TRACKING)
        if (m_damagePropagationEnabled && oldCombined != m_layerTransforms.combined)
            damageWholeLayerIncludingItsRectFromPreviousFrame();
#endif
    }

    m_state.visible = m_state.backfaceVisibility || !m_layerTransforms.combined.isBackFaceVisible();

    auto calculateZ = [&](double x, double y) -> double {
        double z = 0;
        double w = 1;
        m_layerTransforms.combined.map4ComponentPoint(x, y, z, w);
        if (w <= 0) {
            if (!z)
                return 0;
            if (z < 0)
                return -std::numeric_limits<double>::infinity();
            return std::numeric_limits<double>::infinity();
        }
        return z / w;
    };

    auto rect = isFlattened() ? m_flattenedLayer->layerRect() : layerRect();

    data.updateDepthRange(calculateZ(rect.x(), rect.y()));
    data.updateDepthRange(calculateZ(rect.x() + rect.width(), rect.y()));
    data.updateDepthRange(calculateZ(rect.x(), rect.y() + rect.height()));
    data.updateDepthRange(calculateZ(rect.x() + rect.width(), rect.y() + rect.height()));

    if (m_state.backdropLayer)
        m_state.backdropLayer->computeTransformsRecursive(data);

    if (!isFlattened()) {
        if (m_state.maskLayer)
            m_state.maskLayer->computeTransformsRecursive(data);
        if (m_state.replicaLayer)
            m_state.replicaLayer->computeTransformsRecursive(data);
        for (auto* child : m_children) {
            ASSERT(child->m_parent == this);
            child->computeTransformsRecursive(data);
        }
    }

#if USE(COORDINATED_GRAPHICS)
    if (m_backingStore && m_animatedBackingStoreClient)
        m_animatedBackingStoreClient->requestBackingStoreUpdateIfNeeded(m_layerTransforms.futureCombined);
#endif
}

void TextureMapperLayer::prepareForPainting(TextureMapper& textureMapper)
{
    processDescendantLayersFlatteningRequirements();

    ComputeTransformData data;
    computeTransformsRecursive(data);
    textureMapper.setDepthRange(data.zNear, data.zFar);
}

void TextureMapperLayer::paint(TextureMapper& textureMapper)
{
#if PLATFORM(HAIKU)
    const bool tracePaint = traceLayerPaint();
    const bigtime_t startedAt = tracePaint ? system_time() : 0;
#endif
#if !ENABLE(DAMAGE_TRACKING)
    prepareForPainting(textureMapper);
#endif
    TextureMapperPaintOptions options(textureMapper);
    options.surface = textureMapper.currentSurface();
#if USE(SUMMIT)
    s_occludersHaiku.shrink(0);
    s_textureMapperHaiku = &textureMapper;
    s_targetSurfaceHaiku = textureMapper.currentSurface();
    if (s_frameSerialHaiku == s_frameSerialAtPaintHaiku)
        noteFrameDamageHaiku(nullptr);
    s_frameSerialAtPaintHaiku = s_frameSerialHaiku;
    if (occlusionEnabledHaiku()) {
        unsigned order = 0;
        collectOccludersHaiku(order, { FloatRect::infiniteRect() }, true, true);
    }
    auto forgetOccluders = makeScopeExit([] {
        s_occludersHaiku.shrink(0);
        s_paintOrderHaiku = 0;
        s_textureMapperHaiku = nullptr;
        s_targetSurfaceHaiku = nullptr;
    });
#endif
    paintRecursive(options);

    destroyFlattenedDescendantLayers();
#if PLATFORM(HAIKU)
    if (tracePaint) {
        const bigtime_t elapsed = system_time() - startedAt;
        if (elapsed >= 20000)
            std::fprintf(stderr, "Summit layer paint tree: at=%lld total=%.1f id=%u children=%zu\n",
                static_cast<long long>(startedAt), elapsed / 1000.0, m_id, m_children.size());
    }
#endif
}

#if ENABLE(DAMAGE_TRACKING)
Damage& TextureMapperLayer::ensureDamageInLayerCoordinateSpace()
{
    if (!m_damageInLayerCoordinateSpace)
        m_damageInLayerCoordinateSpace = Damage(m_state.size);
    return *m_damageInLayerCoordinateSpace;
}

void TextureMapperLayer::setDamage(Damage&& damage)
{
    // The damage is added not to override the damage that could be inferred from other set* operations.
    if (m_damageInLayerCoordinateSpace)
        m_damageInLayerCoordinateSpace->add(damage);
    else
        m_damageInLayerCoordinateSpace = WTF::move(damage);
}

#if PLATFORM(HAIKU)
// The regions of layers with a filter or a mask that did not change in this
// composition. Filled and emptied by collectDamage() on the compositor thread.
static thread_local Vector<FloatRect> s_unchangedFilterRegionsHaiku;
// What collectDamage() went through, for SUMMIT_DAMAGE_TRACE=2.
static thread_local unsigned s_damageLayersHaiku;
static thread_local unsigned s_damageFilterLayersHaiku;
static thread_local bigtime_t s_damageOverlapTimeHaiku;

static bool damagesFilterLayersAlwaysHaiku()
{
    // Unless asked for (SUMMIT_FILTER_LAYER_DAMAGE=always), filter layers are
    // drawn again only when something reaches them. On the X399 that saved
    // YouTube's video frames 40 surfaces, 10 blur passes and a millisecond of
    // the GPU (56-57 frames a second either way); on the Cubie A7S's PowerVR,
    // where each surface is a render pass of its own, a YouTube frame took
    // 650 ms with them and 290 without.
    static const bool always = [] {
        const char* value = getenv("SUMMIT_FILTER_LAYER_DAMAGE");
        return value && !strcmp(value, "always");
    }();
    return always;
}
#endif

void TextureMapperLayer::collectDamage(TextureMapper& textureMapper, Damage& damage)
{
    TextureMapperPaintOptions options(textureMapper);
    options.surface = textureMapper.currentSurface();

#if PLATFORM(HAIKU)
    s_unchangedFilterRegionsHaiku.clear();
    static const bool traceDamageStats = [] {
        const char* value = getenv("SUMMIT_DAMAGE_TRACE");
        return value && !strcmp(value, "2");
    }();
    const bigtime_t damageStartedAt = traceDamageStats ? system_time() : 0;
    s_damageLayersHaiku = s_damageFilterLayersHaiku = 0;
    s_damageOverlapTimeHaiku = 0;
    s_frameDamageHaiku = &damage;
    s_damageBoundsHaiku = textureMapper.clipBounds();
    s_checkedBackdropsHaiku.shrink(0);
    auto forgetBackdrops = makeScopeExit([] {
        s_frameDamageHaiku = nullptr;
        s_checkedBackdropsHaiku.shrink(0);
    });
#endif
    collectDamageRecursive(options, damage);
#if PLATFORM(HAIKU)
    if (traceDamageStats) {
        std::fprintf(stderr, "Summit damage stats: layers=%u filterLayers=%u overlapMs=%.2f recursiveMs=%.2f regions=%zu\n",
            s_damageLayersHaiku, s_damageFilterLayersHaiku, s_damageOverlapTimeHaiku / 1000.0, (system_time() - damageStartedAt) / 1000.0,
            s_unchangedFilterRegionsHaiku.size());
    }
#endif

    // Use the damage information we inferred while performing
    // layer-level operations such as resizes, transformations, etc.
    ASSERT(m_damageInGlobalCoordinateSpace);
    const auto& clipBounds = options.textureMapper.clipBounds();
#if USE(SUMMIT)
    static const bool traceDamage = [] {
        const char* value = getenv("SUMMIT_DAMAGE_TRACE");
        return value && !strcmp(value, "1");
    }();
    if (traceDamage) {
        for (const auto& rect : *m_damageInGlobalCoordinateSpace)
            std::fprintf(stderr, "Summit damage trace: global %d,%d %dx%d\n", rect.x(), rect.y(), rect.width(), rect.height());
    }
#endif
    for (const auto& rect : *m_damageInGlobalCoordinateSpace)
        damage.add(intersection(rect, clipBounds));
#if USE(SUMMIT)
    // Damage of no layer in particular (a layer removed, resized or moved)
    // may lie under any backdrop.
    for (auto* backdrop : s_checkedBackdropsHaiku) {
        if (backdrop->m_backdropCacheHaiku && damageReachesHaiku(m_damageInGlobalCoordinateSpace.get(), backdrop->m_backdropCacheHaiku->rect))
            backdrop->m_backdropCacheHaiku = nullptr;
    }
#endif
    *m_damageInGlobalCoordinateSpace = Damage(m_state.size);

#if USE(SUMMIT)
    // A filter or a mask is drawn over, or from, what lies where it is: a
    // change there changes what it shows. One that joins the damage can
    // reach the next, so this repeats until none joins.
    auto regions = std::exchange(s_unchangedFilterRegionsHaiku, { });
    bool joined = !damage.isEmpty();
    while (joined && !regions.isEmpty()) {
        joined = false;
        regions.removeAllMatching([&](const FloatRect& region) {
            for (const auto& rect : damage) {
                if (!FloatRect(rect).intersects(region))
                    continue;
                if (traceDamage)
                    std::fprintf(stderr, "Summit damage trace: filter region %.0f,%.0f %.0fx%.0f joins\n", region.x(), region.y(), region.width(), region.height());
                damage.add(region);
                joined = true;
                for (auto* backdrop : s_checkedBackdropsHaiku) {
                    if (backdrop->m_backdropCacheHaiku && enclosingIntRect(region).intersects(backdrop->m_backdropCacheHaiku->rect))
                        backdrop->m_backdropCacheHaiku = nullptr;
                }
                return true;
            }
            return false;
        });
    }
#endif
}

void TextureMapperLayer::collectDamageRecursive(TextureMapperPaintOptions& options, Damage& damage)
{
#if USE(SUMMIT)
    ++s_damageLayersHaiku;
#endif
    if (!isVisible()) {
        if (m_collectDamageDespiteBeingInvisible)
            m_collectDamageDespiteBeingInvisible = false;
        else
            return;
    }

#if USE(SUMMIT)
    if (m_state.backdropLayer)
        m_state.backdropLayer->checkBackdropCacheHaiku(damage);
#endif

    SetForScope scopedOpacity(options.opacity, options.opacity * m_currentOpacity);

    if (preserves3D() || isFlattened() || shouldBlend())
        collectDamageSelfAndChildren(options, damage);
    else
        collectDamageSelfChildrenReplicaFilterAndMask(options, damage);
}

void TextureMapperLayer::collectDamageSelfAndChildren(TextureMapperPaintOptions& options, Damage& damage)
{
    collectDamageSelf(options, damage);

    bool shouldClip = (m_state.masksToBounds || m_state.contentsRectClipsDescendants) && !m_state.preserves3D;
    if (shouldClip) {
        TransformationMatrix clipTransform;
        clipTransform.translate(options.offset.width(), options.offset.height());
        clipTransform.multiply(options.transform);
        clipTransform.multiply(m_layerTransforms.combined);
        if (m_state.contentsRectClipsDescendants)
            options.textureMapper.beginClipWithoutApplying(clipTransform, m_state.contentsClippingRect.rect());
        else {
            clipTransform.translate(m_state.boundsOrigin.x(), m_state.boundsOrigin.y());
            options.textureMapper.beginClipWithoutApplying(clipTransform, layerRect());
        }

        if (options.textureMapper.clipBounds().isEmpty()) {
            options.textureMapper.endClipWithoutApplying();
            return;
        }
    }

    for (auto* child : m_children)
        child->collectDamageRecursive(options, damage);

    if (shouldClip)
        options.textureMapper.endClip();
}

static FloatRect transformRectFromLayerToGlobalCoordinateSpace(const FloatRect& rect, const TransformationMatrix& transform, const TextureMapperPaintOptions& options)
{
    auto transformedRect = transform.mapRect(rect);
    // Some layers are drawn on an intermediate surface and have this offset applied to convert to the
    // intermediate surface coordinates. In order to translate back to actual coordinates,
    // we have to undo it.
    transformedRect.intersect(options.textureMapper.clipBounds());
    transformedRect.move(-options.offset);
    return transformedRect;
}

void TextureMapperLayer::collectDamageSelf(TextureMapperPaintOptions& options, Damage& damage)
{
    ASSERT(m_damagePropagationEnabled);

    m_previousLayerRectInGlobalCoordinateSpace = std::nullopt;
    auto cleanup = WTF::makeScopeExit([&]() {
        m_damageInLayerCoordinateSpace = std::nullopt;
    });

    if (!m_state.visible || !m_state.contentsVisible)
        return;

    const auto targetRect = layerRect();
    if (targetRect.isEmpty())
        return;

    if (m_parent
        && (!isFlattened() || m_flattenedLayer->needsUpdate())
        && !m_state.backgroundColor.isValid()
        && !m_backingStore
        && (!m_state.solidColor.isValid() || !m_state.solidColor.isVisible())
        && !m_contentsLayer) {
        // Layers that have no visuals on their own should not contribute to the damage - except for the root layer.
        return;
    }

#if USE(SUMMIT)
    // CoordinatedPlatformLayer damages a layer whenever a new contents buffer
    // or image arrives. Damaging every contents layer on every composition
    // besides made each page scrollbar, canvas and directly composited image
    // on screen part of every frame's readback (at 200%, a scrollbar and a
    // speck in opposite corners made it the whole frame).
    // SUMMIT_CONTENTS_LAYER_DAMAGE=full restores it.
    static const bool damageContentsLayersAlways = [] {
        const char* value = getenv("SUMMIT_CONTENTS_LAYER_DAMAGE");
        return value && !strcmp(value, "full");
    }();
    if (damageContentsLayersAlways && m_contentsLayer && (!m_damageInLayerCoordinateSpace || m_damageInLayerCoordinateSpace->isEmpty()))
        damageWholeLayer();
#else
    if (m_contentsLayer && (!m_damageInLayerCoordinateSpace || m_damageInLayerCoordinateSpace->isEmpty())) {
        // Layers with content layer are fully damaged for now.
        // FIXME: Remove that special case.
        damageWholeLayer();
    }
#endif

    TransformationMatrix transform;
    transform.translate(options.offset.width(), options.offset.height());
    transform.multiply(options.transform);
    transform.multiply(m_layerTransforms.combined);
    m_previousLayerRectInGlobalCoordinateSpace = transformRectFromLayerToGlobalCoordinateSpace(targetRect, transform, options);

    // Use the damage information we received from the GraphicsLayer
    // along with damage information we inferred while performing
    // layer-level operations such as resizes, transformations, etc.
    const auto& clipBounds = options.textureMapper.clipBounds();
    if (m_damageInLayerCoordinateSpace) {
#if USE(SUMMIT)
        // SUMMIT_DAMAGE_TRACE=1 (ThreadedCompositor): which layers damage.
        static const bool traceDamage = [] {
            const char* value = getenv("SUMMIT_DAMAGE_TRACE");
            return value && !strcmp(value, "1");
        }();
        if (traceDamage && !m_damageInLayerCoordinateSpace->isEmpty()) {
            auto bounds = transformRectFromLayerToGlobalCoordinateSpace(m_damageInLayerCoordinateSpace->bounds(), transform, options);
            std::fprintf(stderr, "Summit damage trace: layer id=%u size=%.0fx%.0f contents=%.0f,%.0f %.0fx%.0f contentsLayer=%d backing=%d solid=%d mode=%d rects=%u global=%.0f,%.0f %.0fx%.0f\n",
                m_id, m_state.size.width(), m_state.size.height(), m_state.contentsRect.x(), m_state.contentsRect.y(), m_state.contentsRect.width(), m_state.contentsRect.height(),
                !!m_contentsLayer, !!m_backingStore, m_state.solidColor.isValid(), static_cast<int>(m_damageInLayerCoordinateSpace->mode()),
                static_cast<unsigned>(m_damageInLayerCoordinateSpace->rects().size()), bounds.x(), bounds.y(), bounds.width(), bounds.height());
        }
#endif
        for (const auto& rect : *m_damageInLayerCoordinateSpace)
            damage.add(intersection(transformRectFromLayerToGlobalCoordinateSpace(rect, transform, options), clipBounds));
    }
}

void TextureMapperLayer::collectDamageSelfChildrenReplicaFilterAndMask(TextureMapperPaintOptions& options, Damage& damage)
{
    const bool hasFilterOrMask = hasFilters() || m_state.maskLayer || (m_state.replicaLayer && m_state.replicaLayer->m_state.maskLayer);
    auto collectDamageSelfAndOthers = [&]() {
        if (hasFilterOrMask)
            collectDamageSelfChildrenFilterAndMask(options, damage);
        else
            collectDamageSelfAndChildren(options, damage);
    };

    if (m_state.replicaLayer) {
        SetForScope scopedReplicaLayer(options.replicaLayer, this);
        SetForScope scopedTransform(options.transform, options.transform);
        options.transform.multiply(replicaTransform());
        collectDamageSelfAndOthers();
    }
    collectDamageSelfAndOthers();
}

void TextureMapperLayer::collectDamageSelfChildrenFilterAndMask(TextureMapperPaintOptions& options, Damage& damage)
{
#if PLATFORM(HAIKU)
    // A layer with a filter is damaged when it or something in it changed,
    // while it animates, and when something else changed where it is
    // (collectDamage() adds those), not in every composition: YouTube has
    // five elements of 190x23 with a blur under its video, and each video
    // frame drew them again (SUMMIT_FILTER_LAYER_DAMAGE=always still does).
    // A mask is a layer of its own that this does not look into.
    bool changed = damagesFilterLayersAlwaysHaiku() || m_state.maskLayer || (m_state.replicaLayer && m_state.replicaLayer->m_state.maskLayer);
    if (!changed) {
        changed = (m_damageInLayerCoordinateSpace && !m_damageInLayerCoordinateSpace->isEmpty()) || m_animations.hasRunningAnimations();
        Damage within(IntRect { 0, 0, 1 << 16, 1 << 16 }, Damage::Mode::BoundingBox);
        collectDamageSelfAndChildren(options, within);
        if (!within.isEmpty())
            changed = true;
    }
    const FloatRect regionBefore = m_accumulatedOverlapRegionDamage;
    ++s_damageFilterLayersHaiku;
    const bigtime_t overlapStartedAt = system_time();
    auto countOverlapTime = makeScopeExit([&] {
        s_damageOverlapTimeHaiku += system_time() - overlapStartedAt;
    });
#endif
    const IntSize maxTextureSize = options.textureMapper.maxTextureSize();
    for (auto& rect : computeConsolidatedOverlapRegionRects(options)) {
        for (int x = rect.x(); x < rect.maxX(); x += maxTextureSize.width()) {
            for (int y = rect.y(); y < rect.maxY(); y += maxTextureSize.height()) {
                IntRect tileRect(IntPoint(x, y), maxTextureSize);
                tileRect.intersect(rect);

                m_accumulatedOverlapRegionDamage.unite(transformRectFromLayerToGlobalCoordinateSpace(tileRect, options.transform, options));
            }
        }
    }

#if USE(SUMMIT)
    if (!changed && m_accumulatedOverlapRegionDamage == regionBefore) {
        // One that draws nothing (and drew nothing before, or it would have
        // changed) shows nothing a change under it could alter. YouTube's
        // empty blurred layer behind the player joined each video frame's
        // damage, and the page around the player was drawn again with it.
        if (!m_accumulatedOverlapRegionDamage.isEmpty() && !drawsNothingHaiku())
            s_unchangedFilterRegionsHaiku.append(m_accumulatedOverlapRegionDamage);
        return;
    }
#endif
    if (!m_accumulatedOverlapRegionDamage.isEmpty()) {
#if USE(SUMMIT)
        static const bool traceDamage = [] {
            const char* value = getenv("SUMMIT_DAMAGE_TRACE");
            return value && !strcmp(value, "1");
        }();
        if (traceDamage) {
            const auto& r = m_accumulatedOverlapRegionDamage;
            std::fprintf(stderr, "Summit damage trace: changed filter layer id=%u filters=%d mask=%d region %.0f,%.0f %.0fx%.0f\n",
                m_id, hasFilters(), !!m_state.maskLayer, r.x(), r.y(), r.width(), r.height());
        }
#endif
        damage.add(m_accumulatedOverlapRegionDamage);
    }
}

void TextureMapperLayer::damageWholeLayer()
{
    if (m_state.size.isEmpty())
        return;

    ensureDamageInLayerCoordinateSpace().makeFull();
}

#if USE(SUMMIT)
// The layer and all it contains. A layer that draws nothing itself (such as a
// view transition's ::view-transition-new() holding the element's own layer)
// drops its own damage in collectDamageSelf(), so a change of its opacity has
// to damage what it contains.
void TextureMapperLayer::damageWholeSubtreeHaiku()
{
    damageWholeLayer();
    for (auto* child : m_children)
        child->damageWholeSubtreeHaiku();
}
#endif

void TextureMapperLayer::damageWholeLayerIncludingItsRectFromPreviousFrame()
{
    damageWholeLayer();

    // In many cases, damaging the whole layer in the "new" state is not enough.
    // When e.g. changing size, transform, etc. the layer (or its parts) effectively disappears from one place
    // and re-appears in another. Therefore the damaging of a layer in the "old" state is required as well.
    if (m_previousLayerRectInGlobalCoordinateSpace) {
        ASSERT(m_damageInGlobalCoordinateSpace);
        m_damageInGlobalCoordinateSpace->add(*m_previousLayerRectInGlobalCoordinateSpace);
    }
}
#endif

void TextureMapperLayer::paintSelf(TextureMapperPaintOptions& options)
{
    if (!m_state.visible || !m_state.contentsVisible)
        return;
    auto targetRect = layerRect();
    if (targetRect.isEmpty())
        return;
#if PLATFORM(HAIKU)
    const bool tracePaint = traceLayerPaint();
    const bigtime_t startedAt = tracePaint ? system_time() : 0;
    bigtime_t transformedAt = startedAt;
    bigtime_t wrappedAt = startedAt;
    bigtime_t backingPaintedAt = startedAt;
    bigtime_t contentsPaintedAt = startedAt;
    auto reportPaint = makeScopeExit([&] {
        if (!tracePaint)
            return;
        const bigtime_t elapsed = system_time() - startedAt;
        if (elapsed >= 4000)
            std::fprintf(stderr, "Summit layer paint self: at=%lld total=%.1f transform=%.1f wrap=%.1f backingPaint=%.1f contentsPaint=%.1f layer=%p id=%u backing=%d contents=%d background=%d solid=%d flat=%d size=%.0fx%.0f\n",
                static_cast<long long>(startedAt), elapsed / 1000.0, (transformedAt - startedAt) / 1000.0,
                (wrappedAt - transformedAt) / 1000.0, (backingPaintedAt - wrappedAt) / 1000.0,
                (contentsPaintedAt - backingPaintedAt) / 1000.0, static_cast<void*>(this), m_id,
                !!m_backingStore, !!m_contentsLayer, m_state.backgroundColor.isValid(),
                m_state.solidColor.isValid() && m_state.solidColor.isVisible(), isFlattened(),
                m_state.size.width(), m_state.size.height());
    });
#endif

    // We apply the following transform to compensate for painting into a surface, and then apply the offset so that the painting fits in the target rect.
    TransformationMatrix transform;
    transform.translate(options.offset.width(), options.offset.height());
    transform.multiply(options.transform);
    transform.multiply(m_layerTransforms.combined);
#if PLATFORM(HAIKU)
    SetForScope scopedPaintOrder(s_paintOrderHaiku, m_paintOrderHaiku);
    TextureMapper::setTraceLayerHaiku(traceIdHaiku(this));
    if (tracePaint)
        contentsPaintedAt = backingPaintedAt = wrappedAt = transformedAt = system_time();
#endif

    if (isFlattened() && !m_flattenedLayer->needsUpdate()) {
        m_flattenedLayer->paintToTextureMapper(options.textureMapper, m_flattenedLayer->layerRect(), transform, options.opacity);
        return;
    }

    TextureMapperSolidColorLayer solidColorLayer;
    TextureMapperBackingStore* backingStore = m_backingStore;
#if USE(SUMMIT)
    // A layer with a background color and tiles (the page's root layer has the
    // document's background color) draws the color under its tiles. Upstream
    // draws the color alone, which hid pages that set their background after
    // the first paint (topcoder.com, GitHub issue #13); tiles alone showed black
    // wherever a tile was not painted yet (GitHub's issue list, a window that
    // was made wider). Where opaque tiles cover all that the clip shows, the
    // color would only be drawn over: that doubled what scrolling a page
    // drew, and on the Cubie A7S's PowerVR a full frame took 40 ms.
    if (m_state.backgroundColor.isValid() && m_backingStore
        && !m_backingStore->coversOpaquelyHaiku(options.textureMapper, targetRect, transform, options.opacity)
        && !isOccludedHaiku(intersection(transform.mapRect(targetRect), FloatRect(options.textureMapper.clipBounds())))) {
        solidColorLayer.setColor(m_state.backgroundColor);
        options.textureMapper.setWrapMode(TextureMapper::WrapMode::Stretch);
        options.textureMapper.setPatternTransform(TransformationMatrix());
        solidColorLayer.paintToTextureMapper(options.textureMapper, targetRect, transform, options.opacity);
    } else if (m_state.backgroundColor.isValid() && m_backingStore) {
        // Covered by the tiles.
    } else
#endif
    if (m_state.backgroundColor.isValid()) {
        solidColorLayer.setColor(m_state.backgroundColor);
        backingStore = &solidColorLayer;
    }

    options.textureMapper.setWrapMode(TextureMapper::WrapMode::Stretch);
    options.textureMapper.setPatternTransform(TransformationMatrix());
#if PLATFORM(HAIKU)
    if (tracePaint)
        contentsPaintedAt = backingPaintedAt = wrappedAt = system_time();
#endif

#if USE(SUMMIT)
    // A layer's background color alone, hidden by what is drawn later.
    if (backingStore == &solidColorLayer && layerOcclusionEnabledHaiku()) {
        auto drawn = intersection(transform.mapRect(targetRect), FloatRect(options.textureMapper.clipBounds()));
        if (isOccludedHaiku(drawn)) {
            TextureMapper::noteCulledHaiku(drawn);
            backingStore = nullptr;
        }
    }
#endif
    if (backingStore) {
        backingStore->paintToTextureMapper(options.textureMapper, targetRect, transform, options.opacity);
        if (m_state.showDebugBorders)
            backingStore->drawBorder(options.textureMapper, m_state.debugBorderColor, m_state.debugBorderWidth, targetRect, transform);
        // Only draw repaint count for the main backing store.
        if (m_state.showRepaintCounter)
            backingStore->drawRepaintCounter(options.textureMapper, m_state.repaintCount, m_state.debugBorderColor, targetRect, transform);
    }
#if PLATFORM(HAIKU)
    if (tracePaint)
        contentsPaintedAt = backingPaintedAt = system_time();
#endif

    TextureMapperPlatformLayer* contentsLayer = m_contentsLayer;
    if (m_state.solidColor.isValid() && m_state.solidColor.isVisible()) {
        solidColorLayer.setColor(m_state.solidColor);
        contentsLayer = &solidColorLayer;
    }

    if (!contentsLayer)
        return;
#if USE(SUMMIT)
    // Contents (a picture, a canvas, a solid color) hidden by what later
    // layers draw.
    if (m_paintOrderHaiku && layerOcclusionEnabledHaiku() && transform.isAffine()) {
        FloatRect contents = intersection(m_state.contentsRect, m_state.contentsClippingRect.rect());
        auto drawn = intersection(transform.mapRect(contents), FloatRect(options.textureMapper.clipBounds()));
        if (isOccludedAtStageHaiku(drawn, 2 * m_paintOrderHaiku + 1)) {
            TextureMapper::noteCulledHaiku(drawn);
            return;
        }
    }
#endif

    if (!m_state.contentsTileSize.isEmpty()) {
        options.textureMapper.setWrapMode(TextureMapper::WrapMode::Repeat);

        auto patternTransform = TransformationMatrix::rectToRect({ { }, m_state.contentsTileSize }, { { }, m_state.contentsRect.size() })
            .translate(m_state.contentsTilePhase.width() / m_state.contentsRect.width(), m_state.contentsTilePhase.height() / m_state.contentsRect.height());
        options.textureMapper.setPatternTransform(patternTransform);
    }

    bool shouldClip = m_state.contentsClippingRect.hasNonZeroRadii() || !m_state.contentsClippingRect.rect().contains(m_state.contentsRect);
    if (shouldClip) {
        options.textureMapper.beginClip(transform, m_state.contentsClippingRect);
    }

    contentsLayer->paintToTextureMapper(options.textureMapper, m_state.contentsRect, transform, options.opacity);

    if (shouldClip)
        options.textureMapper.endClip();

    if (m_state.showDebugBorders)
        contentsLayer->drawBorder(options.textureMapper, m_state.debugBorderColor, m_state.debugBorderWidth, m_state.contentsRect, transform);
#if PLATFORM(HAIKU)
    if (tracePaint)
        contentsPaintedAt = system_time();
#endif
}

#if USE(SUMMIT)
static void commitSurface(TextureMapperPaintOptions&, BitmapTexture&, const IntRect&, float, bool additive);

static void paintRecordedBackdrop(TextureMapperPaintOptions& options, TextureMapperLayer& layer)
{
    auto it = options.paintedBackdrops.find(&layer);
    if (it == options.paintedBackdrops.end() || options.replicaLayer || !options.transform.isIdentity())
        return;

    auto& tiles = it->value;
    if (tiles.size() == 1) {
        auto& tile = tiles.first();
        commitSurface(options, tile.texture.get(), tile.rect, options.opacity, false);
        return;
    }

    // Different ancestor surfaces can visit overlapping parts of a layer.
    // Draw each pixel once, including at the boundary between two tiles.
    auto clip = options.textureMapper.clipBounds();
    clip.move(-options.offset);
    Region remaining(clip);
    for (auto& tile : tiles) {
        auto visible = remaining;
        visible.intersect(tile.rect);
        for (auto rect : visible.rects()) {
            rect.move(options.offset);
            options.textureMapper.beginClip({ }, FloatRoundedRect { FloatRect { rect } });
            commitSurface(options, tile.texture.get(), tile.rect, options.opacity, false);
            options.textureMapper.endClip();
        }
        remaining.subtract(tile.rect);
        if (remaining.isEmpty())
            break;
    }
}
#endif

void TextureMapperLayer::paintBackdrop(TextureMapperPaintOptions& options)
{
    TransformationMatrix clipTransform;
    clipTransform.translate(options.offset.width(), options.offset.height());
    clipTransform.multiply(options.transform);
    clipTransform.multiply(m_layerTransforms.combined);
    options.textureMapper.beginClip(clipTransform, m_state.backdropFiltersRect);
#if USE(SUMMIT)
    if (options.backdropLayer) {
        // A later sibling sees each earlier filter's composited output. Reuse
        // the tiles already painted in this frame, with the current clip.
        // A descendant starts a new backdrop at its own backdrop root.
        if (this != &options.backdropLayer->backdropRootLayer())
            paintRecordedBackdrop(options, *m_state.backdropLayer);
    } else
#endif
        m_state.backdropLayer->paintRecursive(options);
    options.textureMapper.endClip();
}

void TextureMapperLayer::paintSelfAndChildren(TextureMapperPaintOptions& options)
{
#if USE(SUMMIT)
    if (options.reachedBackdropTarget)
        return;
#endif
    if (m_state.backdropLayer && m_state.backdropLayer == options.backdropLayer) {
#if USE(SUMMIT)
        // Stop the entire replay at the filter's effect target. Returning only
        // from this branch lets later siblings leak into the backdrop image.
        options.reachedBackdropTarget = true;
#endif
        return;
    }

#if USE(SUMMIT)
    if (m_state.backdropLayer)
#else
    if (m_state.backdropLayer && !options.backdropLayer)
#endif
        paintBackdrop(options);

    paintSelf(options);

    if (m_children.isEmpty())
        return;

    bool shouldClip = (m_state.masksToBounds || m_state.contentsRectClipsDescendants) && !m_state.preserves3D;
    if (shouldClip) {
        TransformationMatrix clipTransform;
        clipTransform.translate(options.offset.width(), options.offset.height());
        clipTransform.multiply(options.transform);
        clipTransform.multiply(m_layerTransforms.combined);
        if (m_state.contentsRectClipsDescendants)
            options.textureMapper.beginClip(clipTransform, m_state.contentsClippingRect);
        else {
            clipTransform.translate(m_state.boundsOrigin.x(), m_state.boundsOrigin.y());
            options.textureMapper.beginClip(clipTransform, FloatRoundedRect(layerRect()));
        }

        // If as a result of beginClip(), the clipping area is empty, it means that the intersection of the previous
        // clipping area and the current one don't have any pixels in common. In this case we can skip painting the
        // children as they will be clipped out (see https://bugs.webkit.org/show_bug.cgi?id=181080).
        if (options.textureMapper.clipBounds().isEmpty()) {
            options.textureMapper.endClip();
            return;
        }
    }

    if (!isFlattened() || m_flattenedLayer->needsUpdate()) {
        for (auto* child : m_children) {
            child->paintRecursive(options);
#if USE(SUMMIT)
            if (options.reachedBackdropTarget)
                break;
#endif
        }
    }

    if (shouldClip)
        options.textureMapper.endClip();
}

bool TextureMapperLayer::shouldBlend() const
{
    if (m_state.preserves3D)
        return false;

#if USE(SUMMIT)
    // mix-blend-mode: plus-lighter (a view transition's cross-fade of
    // ::view-transition-old/new): the layer is painted into a surface that
    // is added to what is under it, and the layer that holds such layers is
    // painted into a surface of its own, so that they add up to each other
    // and not to what is behind (the isolation the image pair asks for).
    // Other blend modes are drawn normally, as before.
    if (involvesPlusLighterHaiku())
        return true;
#endif
    return m_currentOpacity < 1;
}

bool TextureMapperLayer::flattensAsLeafOf3DSceneOr3DPerspective() const
{
    bool hasPerspective = m_layerTransforms.localTransform.hasPerspective() && m_layerTransforms.localTransform.m34() != -1.f;
    if ((isLeafOf3DRenderingContext() || hasPerspective) && !m_children.isEmpty() && !m_layerTransforms.localTransform.isAffine())
        return true;

    return false;
}

bool TextureMapperLayer::isVisible() const
{
    if (m_state.size.isEmpty() && (m_state.masksToBounds || m_state.maskLayer || m_children.isEmpty()))
        return false;
    if (!m_state.visible && m_children.isEmpty())
        return false;
    if (!m_state.contentsVisible && m_children.isEmpty())
        return false;
    if (m_currentOpacity < s_opacityVisibilityThreshold)
        return false;
    return true;
}

void TextureMapperLayer::paintSelfAndChildrenWithReplica(TextureMapperPaintOptions& options)
{
    if (m_state.replicaLayer) {
        SetForScope scopedReplicaLayer(options.replicaLayer, this);
        SetForScope scopedTransform(options.transform, options.transform);
        options.transform.multiply(replicaTransform());
        paintSelfAndChildren(options);
    }

    paintSelfAndChildren(options);
}

TransformationMatrix TextureMapperLayer::replicaTransform()
{
    return TransformationMatrix(m_state.replicaLayer->m_layerTransforms.combined)
        .multiply(m_layerTransforms.combined.inverse().value_or(TransformationMatrix()));
}

static void resolveOverlaps(const IntRect& newRegion, Region& overlapRegion, Region& nonOverlapRegion)
{
    Region newOverlapRegion(newRegion);
    newOverlapRegion.intersect(nonOverlapRegion);
    nonOverlapRegion.subtract(newOverlapRegion);
    overlapRegion.unite(newOverlapRegion);

    Region newNonOverlapRegion(newRegion);
    newNonOverlapRegion.subtract(overlapRegion);
    nonOverlapRegion.unite(newNonOverlapRegion);
}

template<typename T>
struct Point4D {
    T x;
    T y;
    T z;
    T w;
};

template<typename T>
Point4D<T> operator+(Point4D<T> s, Point4D<T> t)
{
    return { s.x + t.x, s.y + t.y, s.z + t.z, s.w + t.w };
}

template<typename T>
Point4D<T> operator-(Point4D<T> s, Point4D<T> t)
{
    return { s.x - t.x, s.y - t.y, s.z - t.z, s.w - t.w };
}

template<typename T>
Point4D<T> operator*(T s, Point4D<T> t)
{
    return { s * t.x, s * t.y, s * t.z, s * t.w };
}

template<typename T>
struct MinMax {
    T min;
    T max;
};

IntRect transformedBoundingBox(const TransformationMatrix& transform, FloatRect rect, const IntRect& clip)
{
    using Point = Point4D<double>;
    auto mapPoint = [&](FloatPoint p) -> Point {
        double x = p.x();
        double y = p.y();
        double z = 0;
        double w = 1;
        transform.map4ComponentPoint(x, y, z, w);
        return { x, y, z, w };
    };

    WTF_ALLOW_UNSAFE_BUFFER_USAGE_BEGIN // GLib/Win port
    Point vertex[] = {
        mapPoint(rect.minXMinYCorner()),
        mapPoint(rect.maxXMinYCorner()),
        mapPoint(rect.maxXMaxYCorner()),
        mapPoint(rect.minXMaxYCorner())
    };
    bool isPositive[] = {
        vertex[0].w >= 0,
        vertex[1].w >= 0,
        vertex[2].w >= 0,
        vertex[3].w >= 0
    };

    auto findFirstPositiveVertex = [&]() {
        int i = 0;
        for (; i < 4; i++) {
            if (isPositive[i])
                return i;
        }
        return i;
    };
    auto findFirstNegativeVertex = [&]() {
        int i = 0;
        for (; i < 4; i++) {
            if (!isPositive[i])
                return i;
        }
        return i;
    };

    auto leftVertexIndex = [](int i) {
        return (i + 1) % 4;
    };
    auto diagonalVertexIndex = [](int i) {
        return (i + 2) % 4;
    };
    auto rightVertexIndex = [](int i) {
        return (i + 3) % 4;
    };

    auto minMax2 = [](double d1, double d2) -> MinMax<double> {
        if (d1 < d2)
            return { d1, d2 };
        return { d2, d1 };
    };
    auto minMax3 = [&](double d1, double d2, double d3) -> MinMax<double> {
        auto minmax = minMax2(d1, d2);
        return { std::min(minmax.min, d3), std::max(minmax.max, d3) };
    };
    auto minMax4 = [&](double d1, double d2, double d3, double d4) -> MinMax<double> {
        auto minmax1 = minMax2(d1, d2);
        auto minmax2 = minMax2(d3, d4);
        return { std::min(minmax1.min, minmax2.min), std::max(minmax1.max, minmax2.max) };
    };

    auto clipped = [&](const MinMax<double>& xMinMax, const MinMax<double>& yMinMax) -> IntRect {
        int minX = std::max<double>(xMinMax.min, clip.x());
        int minY = std::max<double>(yMinMax.min, clip.y());
        int maxX = std::min<double>(xMinMax.max, clip.maxX());
        int maxY = std::min<double>(yMinMax.max, clip.maxY());
        return { minX, minY, maxX - minX, maxY - minY };
    };

    auto toPositive = [&](Point positive, Point negative) -> Point {
        ASSERT(positive.w > 0);
        ASSERT(negative.w <= 0);
        auto v = positive.w * negative - negative.w * positive;
        v.w = 0;
        return v;
    };
    auto boundingBoxPPP = [&](Point p1, Point p2, Point p3) -> IntRect {
        ASSERT(p1.w >= 0);
        ASSERT(p2.w >= 0);
        ASSERT(p3.w >= 0);
        auto xMinMax = minMax3(p1.x / p1.w, p2.x / p2.w, p3.x / p3.w);
        auto yMinMax = minMax3(p1.y / p1.w, p2.y / p2.w, p3.y / p3.w);
        return clipped(xMinMax, yMinMax);
    };
    auto boundingBoxPPN = [&](Point p1, Point p2, Point n3) -> IntRect {
        return boundingBoxPPP(p1, p2, toPositive(p1, n3));
    };
    auto boundingBoxPNN = [&](Point p1, Point n2, Point n3) -> IntRect {
        return boundingBoxPPP(p1, toPositive(p1, n2), toPositive(p1, n3));
    };

    auto boundingBoxPPPByIndex = [&](int i1, int i2, int i3) {
        return boundingBoxPPP(vertex[i1], vertex[i2], vertex[i3]);
    };
    auto boundingBoxPPNByIndex = [&](int i1, int i2, int i3) {
        return boundingBoxPPN(vertex[i1], vertex[i2], vertex[i3]);
    };
    auto boundingBoxPNNByIndex = [&](int i1, int i2, int i3) {
        return boundingBoxPNN(vertex[i1], vertex[i2], vertex[i3]);
    };

    int count = isPositive[0] + isPositive[1] + isPositive[2] + isPositive[3];
    switch (count) {
    case 0:
        return { };
    case 1: {
        int i = findFirstPositiveVertex();
        ASSERT(i < 4);
        return boundingBoxPNNByIndex(i, rightVertexIndex(i), leftVertexIndex(i));
    }
    case 2: {
        int i = findFirstPositiveVertex();
        ASSERT(i < 3);
        if (!i && isPositive[3])
            i = 3;
        int positiveRightIndex = i;
        int positiveLeftIndex = leftVertexIndex(i);
        ASSERT(isPositive[positiveLeftIndex]);
        return unionRect(boundingBoxPPNByIndex(positiveRightIndex, positiveLeftIndex, leftVertexIndex(positiveLeftIndex)), boundingBoxPPNByIndex(positiveRightIndex, positiveLeftIndex, rightVertexIndex(positiveRightIndex)));
    }
    case 3: {
        int i = findFirstNegativeVertex();
        ASSERT(i < 4);
        return unionRect(boundingBoxPPNByIndex(leftVertexIndex(i), rightVertexIndex(i), i), boundingBoxPPPByIndex(leftVertexIndex(i), rightVertexIndex(i), diagonalVertexIndex(i)));
    }
    case 4: {
        auto xMinMax = minMax4(vertex[0].x / vertex[0].w, vertex[1].x / vertex[1].w, vertex[2].x / vertex[2].w, vertex[3].x / vertex[3].w);
        auto yMinMax = minMax4(vertex[0].y / vertex[0].w, vertex[1].y / vertex[1].w, vertex[2].y / vertex[2].w, vertex[3].y / vertex[3].w);
        return clipped(xMinMax, yMinMax);
    }
    }
    WTF_ALLOW_UNSAFE_BUFFER_USAGE_END
    ASSERT_NOT_REACHED();
    return { };
}

#if USE(SUMMIT)
// SUMMIT_CLIP_LAYER_OVERLAPS=0: a layer that clips its children counts as one
// rect when a translucent ancestor looks for overlapping descendants, as upstream.
static bool clipLayerOverlapsHaiku()
{
    static const bool enabled = [] {
        const char* value = std::getenv("SUMMIT_CLIP_LAYER_OVERLAPS");
        return !value || strcmp(value, "0");
    }();
    return enabled;
}
#endif

void TextureMapperLayer::computeOverlapRegions(ComputeOverlapRegionData& data, const TransformationMatrix& accumulatedReplicaTransform, bool includesReplica)
{
    if (!m_state.visible || !m_state.contentsVisible)
        return;

#if USE(SUMMIT)
    // A clipping layer (masksToBounds, nothing else) used to be one rect here,
    // with its children not looked at, so a translucent ancestor saw no overlap
    // and gave each descendant the opacity on its own: what lay under an opaque
    // descendant showed through it. ::view-transition-new(root) fading in over
    // the page's own layers (in a clipping layer) showed the cards under
    // YouTube's and the fixture's sticky header. Its children are now looked at,
    // clipped to it.
    const bool clipsChildrenHaiku = data.mode == ComputeOverlapRegionMode::Intersection && m_state.masksToBounds
        && !m_children.isEmpty() && !m_state.maskLayer && !hasFilters() && !hasBackdrop() && !isFlattened()
        && !m_state.replicaLayer && clipLayerOverlapsHaiku();
#else
    const bool clipsChildrenHaiku = false;
#endif

    FloatRect localBoundingRect;
    if (isFlattened() && !m_isBackdrop)
        localBoundingRect = m_flattenedLayer->layerRect();
    else if (clipsChildrenHaiku && !m_backingStore)
        localBoundingRect = m_contentsLayer || m_state.solidColor.isVisible() ? m_state.contentsRect : FloatRect();
    else if (m_backingStore || m_state.masksToBounds || m_state.maskLayer || hasFilters() || hasBackdrop())
        localBoundingRect = layerRect();
    else if (m_contentsLayer || m_state.solidColor.isVisible())
        localBoundingRect = m_state.contentsRect;

    if (m_currentFilters.hasOutsets() && !m_state.backdropLayer && !m_state.masksToBounds && !m_state.maskLayer) {
        auto outsets = m_currentFilters.outsets();
        localBoundingRect.move(-outsets.left(), -outsets.top());
        localBoundingRect.expand(outsets.left() + outsets.right(), outsets.top() + outsets.bottom());
    }

    TransformationMatrix transform(accumulatedReplicaTransform);
    transform.multiply(m_layerTransforms.combined);

    IntRect viewportBoundingRect = transformedBoundingBox(transform, localBoundingRect, data.clipBounds);

    switch (data.mode) {
    case ComputeOverlapRegionMode::Intersection:
        resolveOverlaps(viewportBoundingRect, data.overlapRegion, data.nonOverlapRegion);
        break;
    case ComputeOverlapRegionMode::Union:
    case ComputeOverlapRegionMode::Mask:
        data.overlapRegion.unite(viewportBoundingRect);
        break;
    }

    if (m_state.replicaLayer && includesReplica) {
        TransformationMatrix newReplicaTransform(accumulatedReplicaTransform);
        newReplicaTransform.multiply(replicaTransform());
        computeOverlapRegions(data, newReplicaTransform, false);
    }

    if (clipsChildrenHaiku) {
        auto clipBounds = data.clipBounds;
        data.clipBounds.intersect(transformedBoundingBox(transform, layerRect(), clipBounds));
        if (!data.clipBounds.isEmpty()) {
            for (auto* child : m_children)
                child->computeOverlapRegions(data, accumulatedReplicaTransform);
        }
        data.clipBounds = clipBounds;
        return;
    }

    if (!m_state.masksToBounds && data.mode != ComputeOverlapRegionMode::Mask && !isFlattened()) {
        for (auto* child : m_children)
            child->computeOverlapRegions(data, accumulatedReplicaTransform);
    }
}

#if USE(SUMMIT)
// Whether this layer holds plus-lighter layers that add to something else it
// shows. One alone added to the transparent surface of its
// group and then drawn over the backdrop is the same as drawing it normally,
// without the extra 8-bit pass that put text edges one unit off (a view
// transition's start and end, where one of old and new has opacity 0;
// table-caption, #182).
bool TextureMapperLayer::isPlusLighterGroupHaiku() const
{
    // Anything else the group shows (its own content, other children) is
    // what a plus-lighter child adds to.
    bool hasPlusLighter = false;
    unsigned shown = m_backingStore || m_contentsLayer || m_state.backgroundColor.isVisible() || m_state.solidColor.isVisible();
    for (auto* child : m_children) {
        if (!child->m_state.visible || child->m_currentOpacity < s_opacityVisibilityThreshold)
            continue;
        ++shown;
        hasPlusLighter |= child->m_state.blendMode == BlendMode::PlusLighter;
    }
    return hasPlusLighter && shown > 1;
}

// Drawn added to what is under it: plus-lighter, in a group where it adds up.
bool TextureMapperLayer::isPlusLighterHaiku() const
{
    return m_state.blendMode == BlendMode::PlusLighter && m_parent && m_parent->isPlusLighterGroupHaiku();
}

bool TextureMapperLayer::involvesPlusLighterHaiku() const
{
    return isPlusLighterHaiku() || isPlusLighterGroupHaiku();
}
#endif

void TextureMapperLayer::paintUsingOverlapRegions(TextureMapperPaintOptions& options)
{
#if USE(SUMMIT)
    // A plus-lighter layer, or one holding such layers, is all painted
    // through its surface (see shouldBlend()): parts without overlaps cannot
    // be drawn straight to the target as an opacity group's can.
    if (involvesPlusLighterHaiku()) {
        IntSize maxTextureSize = options.textureMapper.maxTextureSize();
        for (auto& rect : computeConsolidatedOverlapRegionRects(options)) {
            for (int x = rect.x(); x < rect.maxX(); x += maxTextureSize.width()) {
                for (int y = rect.y(); y < rect.maxY(); y += maxTextureSize.height()) {
                    IntRect tileRect(IntPoint(x, y), maxTextureSize);
                    tileRect.intersect(rect);
                    paintWithIntermediateSurface(options, tileRect);
                }
            }
        }
        return;
    }
#endif
    Region overlapRegion;
    Region nonOverlapRegion;
    auto mode = ComputeOverlapRegionMode::Intersection;
    ComputeOverlapRegionData data {
        mode,
        options.textureMapper.clipBounds(),
        overlapRegion,
        nonOverlapRegion
    };
    data.clipBounds.move(-options.offset);
    computeOverlapRegions(data, options.transform);
    if (overlapRegion.isEmpty()) {
        paintSelfChildrenReplicaFilterAndMask(options);
        return;
    }

    // Having both overlap and non-overlap regions carries some overhead. Avoid it if the overlap area
    // is big anyway.
    if (overlapRegion.totalArea() > nonOverlapRegion.totalArea()) {
        overlapRegion.unite(nonOverlapRegion);
        nonOverlapRegion = Region();
    }

    nonOverlapRegion.translate(options.offset);
    auto rects = nonOverlapRegion.rects();

    for (auto& rect : rects) {
        options.textureMapper.beginClip(TransformationMatrix(), FloatRoundedRect(rect));
        paintSelfChildrenReplicaFilterAndMask(options);
        options.textureMapper.endClip();
    }

    rects = overlapRegion.rects();
    static const size_t OverlapRegionConsolidationThreshold = 4;
    if (nonOverlapRegion.isEmpty() && rects.size() > OverlapRegionConsolidationThreshold) {
        rects.clear();
        rects.append(overlapRegion.bounds());
    }

    IntSize maxTextureSize = options.textureMapper.maxTextureSize();
    for (auto& rect : rects) {
        for (int x = rect.x(); x < rect.maxX(); x += maxTextureSize.width()) {
            for (int y = rect.y(); y < rect.maxY(); y += maxTextureSize.height()) {
                IntRect tileRect(IntPoint(x, y), maxTextureSize);
                tileRect.intersect(rect);

                paintWithIntermediateSurface(options, tileRect);
            }
        }
    }
}

IntRect TextureMapperLayer::filterSourceClipBounds(const IntRect& clipBounds, TextureMapperPaintOptions& options) const
{
    if (!hasFilters() || !m_currentFilters.hasOutsets())
        return clipBounds;

    TransformationMatrix layerToDevice(options.transform);
    layerToDevice.multiply(m_layerTransforms.combined);
    if (!layerToDevice.isAffine())
        return clipBounds;
    auto deviceToLayer = layerToDevice.inverse();
    if (!deviceToLayer)
        return clipBounds;

    // Like Chromium, also include the content outside the clip that the filters read, for example content
    // whose drop shadow falls into the clip. The filters read past each edge by the outset on the opposite side.
    auto outsets = m_currentFilters.outsets();
    auto localReach = deviceToLayer->mapRect(FloatRect(clipBounds));
    localReach.move(-outsets.right(), -outsets.bottom());
    localReach.expand(outsets.left() + outsets.right(), outsets.top() + outsets.bottom());

    auto reach = enclosingIntRect(layerToDevice.mapRect(localReach));
    reach.unite(clipBounds);

    // If that does not fit a single texture, use the clip only.
    auto maxTextureSize = options.textureMapper.maxTextureSize();
    if (reach.width() > maxTextureSize.width() || reach.height() > maxTextureSize.height())
        return clipBounds;
    return reach;
}

Vector<IntRect, 1> TextureMapperLayer::computeConsolidatedOverlapRegionRects(TextureMapperPaintOptions& options)
{
    Region overlapRegion;
    Region nonOverlapRegion;
    auto mode = ComputeOverlapRegionMode::Union;
    if (m_state.maskLayer || (options.replicaLayer == this && m_state.replicaLayer->m_state.maskLayer))
        mode = ComputeOverlapRegionMode::Mask;
    ComputeOverlapRegionData data {
        mode,
        options.textureMapper.clipBounds(),
        overlapRegion,
        nonOverlapRegion
    };
    data.clipBounds.move(-options.offset);
    data.clipBounds = filterSourceClipBounds(data.clipBounds, options);
    computeOverlapRegions(data, options.transform, false);
    ASSERT(nonOverlapRegion.isEmpty());

#if USE(SUMMIT)
    // A filtered or masked layer no larger than the view gets a surface for
    // all of it, not for the part in view: that part changed size in every
    // frame while the page scrolled, and every new size was a new texture
    // (on the laptop a GPU allocation of milliseconds; 80 % of github.com's
    // compositor thread). What lies outside the view is clipped when the
    // surface is drawn, and a blur at the view's edge now has the pixels
    // beyond it. SUMMIT_CLIPPED_FILTER_SURFACES=1 sizes them to the view.
    static const bool wholeLayer = [] {
        const char* value = getenv("SUMMIT_CLIPPED_FILTER_SURFACES");
        return !value || strcmp(value, "1");
    }();
    if (wholeLayer && !overlapRegion.isEmpty() && options.transform.isAffine() && m_layerTransforms.combined.isAffine()) {
        Region wholeRegion;
        Region unusedRegion;
        ComputeOverlapRegionData whole {
            mode,
            IntRect(-(1 << 24), -(1 << 24), 1 << 25, 1 << 25),
            wholeRegion,
            unusedRegion
        };
        computeOverlapRegions(whole, options.transform, false);
        auto bounds = wholeRegion.bounds();
        auto maxTextureSize = options.textureMapper.maxTextureSize();
        if (!bounds.isEmpty() && bounds.width() <= maxTextureSize.width() && bounds.height() <= maxTextureSize.height()
            && uint64_t(bounds.width()) * bounds.height() <= uint64_t(data.clipBounds.width()) * data.clipBounds.height())
            return { bounds };
        // Larger than the view: the part in view, widened to a 256-pixel grid
        // that starts at the layer's corner, so a layer scrolling past asks
        // for a few sizes again and again instead of a new one in each frame
        // (github.com: two 1962-pixel-wide blur textures of a new height in
        // every frame).
        auto visible = overlapRegion.bounds();
        if (!bounds.isEmpty() && bounds.contains(visible)) {
            constexpr int grid = 256;
            auto down = [&](int value, int origin) { return origin + (value - origin) / grid * grid; };
            auto up = [&](int value, int origin, int limit) { return std::min(limit, origin + (value - origin + grid - 1) / grid * grid); };
            IntRect aligned;
            aligned.shiftXEdgeTo(down(visible.x(), bounds.x()));
            aligned.shiftYEdgeTo(down(visible.y(), bounds.y()));
            aligned.shiftMaxXEdgeTo(up(visible.maxX(), bounds.x(), bounds.maxX()));
            aligned.shiftMaxYEdgeTo(up(visible.maxY(), bounds.y(), bounds.maxY()));
            if (aligned.width() <= maxTextureSize.width() && aligned.height() <= maxTextureSize.height())
                return { aligned };
        }
    }
#endif

    auto rects = overlapRegion.rects();
    static const size_t OverlapRegionConsolidationThreshold = 4;
    if (rects.size() > OverlapRegionConsolidationThreshold) {
        rects.clear();
        rects.append(overlapRegion.bounds());
    }

    return rects;
}

#if USE(SUMMIT)
static void commitSurface(TextureMapperPaintOptions&, BitmapTexture&, const IntRect&, float, bool additive = false);
#if USE(SUMMIT)
#define PLUS_LIGHTER_HAIKU isPlusLighterHaiku()
#else
#define PLUS_LIGHTER_HAIKU false
#endif

// The filtered result depends on the contents, the filters and the scale,
// which the filter cache compares, not on the opacity it is drawn with: an
// opacity animation or one that moves the layer does not have to make it
// again. SUMMIT_FILTER_CACHE_ANIMATED=0 keeps any running animation out of
// the cache.
bool TextureMapperLayer::filterCacheBlockedByAnimationsHaiku() const
{
    static const bool onlyFilterAnimations = [] {
        const char* value = std::getenv("SUMMIT_FILTER_CACHE_ANIMATED");
        return !value || std::strcmp(value, "0");
    }();
    if (!onlyFilterAnimations)
        return m_animations.hasRunningAnimations();
    return m_animations.hasActiveAnimationsOfType(AnimatedProperty::Filter);
}

bool TextureMapperLayer::paintFilteredFromCacheHaiku(TextureMapperPaintOptions& options)
{
    static const bool enabled = [] {
        const char* value = std::getenv("SUMMIT_FILTER_CACHE");
        return !value || std::strcmp(value, "0");
    }();
    // Only a layer of its own (no children, mask, replica, backdrop, 3D) that
    // is drawn straight into the target with no more than a scale and a
    // translation, whose filters do not animate, and whose contents are known
    // not to have changed.
    const auto& transform = m_layerTransforms.combined;
    // Also inside another layer's surface (group opacity) and in a backdrop
    // filter's copy of what is behind it, which paint layers with their own
    // transforms, moved by the surface's offset: getartcraft.com's blurred
    // glows were filtered again in each frame for the backdrop over them.
    // SUMMIT_FILTER_CACHE_IN_SURFACES=0 keeps the cache to the target.
    static const bool inSurfaces = [] {
        const char* value = std::getenv("SUMMIT_FILTER_CACHE_IN_SURFACES");
        return !value || std::strcmp(value, "0");
    }();
    bool cachable = enabled && hasFilters() && m_children.isEmpty() && !m_state.maskLayer && !m_state.replicaLayer && !hasBackdrop()
        && !isFlattened() && !preserves3D() && !options.replicaLayer && !m_isBackdrop
        && (inSurfaces || (!options.backdropLayer && options.offset.isZero())) && options.transform.isIdentity() && !filterCacheBlockedByAnimationsHaiku()
        && transform.isAffine() && !transform.b() && !transform.c()
        && (!m_backingStore || (m_backingStore->contentVersionHaiku() && m_backingStore->isCompleteHaiku()))
        && (!m_contentsLayer || m_contentsLayer->isImmutableHaiku());
    if (!cachable && TextureMapper::tracesDrawsHaiku() && hasFilters()) {
        const char* reason = !enabled ? "off" : !m_children.isEmpty() ? "children" : m_state.maskLayer ? "mask" : hasBackdrop() || m_isBackdrop ? "backdrop"
            : !inSurfaces && (options.backdropLayer || !options.offset.isZero()) ? "in a surface" : !options.transform.isIdentity() ? "transformed" : filterCacheBlockedByAnimationsHaiku() ? "filter animation"
            : !transform.isAffine() || transform.b() || transform.c() ? "transform"
            : m_backingStore && !(m_backingStore->contentVersionHaiku() && m_backingStore->isCompleteHaiku()) ? "tiles incomplete"
            : m_contentsLayer && !m_contentsLayer->isImmutableHaiku() ? "contents" : "other";
        std::fprintf(stderr, "Summit draw trace: filter cache layer=%u not=%s\n", traceIdHaiku(this), reason);
    }
    FloatRect local = layerRect();
    if (cachable && m_currentFilters.hasOutsets()) {
        auto outsets = m_currentFilters.outsets();
        local.move(-outsets.left(), -outsets.top());
        local.expand(outsets.left() + outsets.right(), outsets.top() + outsets.bottom());
    }
    IntRect whole = cachable ? enclosingIntRect(transform.mapRect(local)) : IntRect();
    IntSize maxTextureSize = options.textureMapper.maxTextureSize();
    // Not for a layer much larger than a screen.
    if (whole.isEmpty() || whole.width() > maxTextureSize.width() || whole.height() > maxTextureSize.height()
        || double(whole.width()) * whole.height() > 4e6) {
        m_filterCacheHaiku = nullptr;
        return false;
    }

    // Nothing of it shows in this composition (the clip is in the pixels of
    // the surface drawn into).
    IntRect shown = whole;
    shown.move(options.offset);
    if (!shown.intersects(options.textureMapper.clipBounds()))
        return true;

    auto& cache = m_filterCacheHaiku;
    bool reusable = cache && cache->texture && cache->scaleX == transform.a() && cache->scaleY == transform.d()
        && cache->backingStore == m_backingStore && (!m_backingStore || cache->backingVersion == m_backingStore->contentVersionHaiku())
        && cache->contents == m_contentsLayer && cache->size == m_state.size && cache->filters == m_currentFilters
        && cache->solidColor == m_state.solidColor && cache->backgroundColor == m_state.backgroundColor
        && cache->contentsRect == m_state.contentsRect && cache->contentsClippingRect == m_state.contentsClippingRect;
    // Moved by whole pixels: the pixels are drawn again as they are.
    double dx = reusable ? transform.e() - cache->translateX : 0;
    double dy = reusable ? transform.f() - cache->translateY : 0;
    if (reusable && (dx != std::round(dx) || dy != std::round(dy)))
        reusable = false;
    if (TextureMapper::tracesDrawsHaiku() && !reusable) {
        // SUMMIT_DRAW_TRACE: why a filtered layer is filtered again.
        const char* reason = !cache ? "new" : cache->scaleX != transform.a() || cache->scaleY != transform.d() ? "scale"
            : cache->backingStore != m_backingStore || (m_backingStore && cache->backingVersion != m_backingStore->contentVersionHaiku()) ? "tiles"
            : cache->contents != m_contentsLayer ? "contents" : cache->size != m_state.size ? "size" : cache->filters != m_currentFilters ? "filters"
            : cache->solidColor != m_state.solidColor || cache->backgroundColor != m_state.backgroundColor ? "color"
            : cache->contentsRect != m_state.contentsRect || cache->contentsClippingRect != m_state.contentsClippingRect ? "contentsRect" : "fraction";
        std::fprintf(stderr, "Summit draw trace: filter cache layer=%u again=%s move=%.2f,%.2f\n", traceIdHaiku(this), reason, dx, dy);
    }

    IntRect target;
    if (reusable) {
        target = cache->rect;
        target.move(static_cast<int>(std::round(dx)), static_cast<int>(std::round(dy)));
    } else {
        // Surface sizes on a 64-pixel grid when the filters reach outside the
        // layer (blur, drop shadow) and the surface's size changed since it
        // was last painted: a blurred layer whose size changes in every frame
        // (getartcraft.com: glows animated in size, a surface and blur
        // textures of a new size, so new GPU textures, each frame) reuses the
        // textures of the frames before. A layer of a steady size keeps its
        // exact surface (github.com's worst frames grew with the padding).
        // The margin kept for the filters' reach is transparent, so the
        // padding past it stays transparent (a blur's downscaled passes fall
        // on a slightly different grid: near its edge a pixel may differ by
        // 10 %). SUMMIT_FILTER_SURFACE_GRID=0 uses the exact size.
        static const int surfaceGrid = [] {
            const char* value = std::getenv("SUMMIT_FILTER_SURFACE_GRID");
            return value ? std::max(1, std::atoi(value)) : 64;
        }();
        IntSize surfaceSize = whole.size();
        // A pixel or two is the rounding of a layer moved by a fraction of a
        // pixel; the pool keeps both sizes, and the surface stays exact.
        bool sizeChanged = cache && (std::abs(cache->rect.width() - whole.width()) > 2 || std::abs(cache->rect.height() - whole.height()) > 2);
        if (surfaceGrid > 1 && m_currentFilters.hasOutsets() && sizeChanged) {
            surfaceSize = IntSize(std::min(roundUpToMultipleOf(surfaceGrid, whole.width()), maxTextureSize.width()),
                std::min(roundUpToMultipleOf(surfaceGrid, whole.height()), maxTextureSize.height()));
        }
        auto surface = BitmapTexturePool::singleton().acquireBucketedTextureHaiku(surfaceSize, { BitmapTexture::Flags::SupportsAlpha });
        {
            SetForScope scopedSurface(options.surface, surface.ptr());
            SetForScope scopedOffset(options.offset, -toIntSize(whole.location()));
            SetForScope scopedOpacity(options.opacity, 1);
            paintIntoSurface(options);
            surface = Ref { *options.surface };
        }
        cache = makeUnique<FilterCacheHaiku>();
        cache->texture = surface.ptr();
        cache->rect = whole;
        cache->translateX = transform.e();
        cache->translateY = transform.f();
        cache->scaleX = transform.a();
        cache->scaleY = transform.d();
        cache->backingStore = m_backingStore;
        cache->backingVersion = m_backingStore ? m_backingStore->contentVersionHaiku() : 0;
        cache->contents = m_contentsLayer;
        cache->size = m_state.size;
        cache->filters = m_currentFilters;
        cache->solidColor = m_state.solidColor;
        cache->backgroundColor = m_state.backgroundColor;
        cache->contentsRect = m_state.contentsRect;
        cache->contentsClippingRect = m_state.contentsClippingRect;
        target = whole;
    }
    // The texture may be larger than the layer's rectangle (see above): it
    // is drawn at its own size from the rectangle's corner.
    commitSurface(options, *cache->texture, IntRect(target.location(), cache->texture->size()), options.opacity, PLUS_LIGHTER_HAIKU);
    return true;
}

static Ref<BitmapTexture> acquireSurfaceHaiku(const IntSize&);

static void recordBackdropTile(TextureMapperPaintOptions& options, TextureMapperLayer& layer, BitmapTexture& texture, const IntRect& rect)
{
    if (options.backdropLayer || options.replicaLayer || !options.transform.isIdentity())
        return;
    auto& tiles = options.paintedBackdrops.ensure(&layer, [] { return Vector<TextureMapperPaintOptions::PaintedBackdropTile, 1> { }; }).iterator->value;
    // Discard redundant tiles from repeated visits under parent surfaces.
    tiles.removeAllMatching([&](const auto& tile) { return rect.contains(tile.rect); });
    if (!tiles.containsIf([&](const auto& tile) { return tile.rect.contains(rect); }))
        tiles.append({ texture, rect });
}


bool TextureMapperLayer::paintBackdropFromCacheHaiku(TextureMapperPaintOptions& options)
{
    static const bool enabled = [] {
        const char* value = std::getenv("SUMMIT_BACKDROP_CACHE");
        return !value || std::strcmp(value, "0");
    }();
    if (!m_isBackdrop)
        return false;
    // Only a backdrop not drawn into another backdrop's copy, with no more
    // than a scale and a translation, whose filters do not animate. Inside
    // another layer's surface (a masked or rounded layer that owns the
    // backdrop: getartcraft.com's panels) the surfaces are only moved, so
    // its place there is its place in the target moved by their offset.
    const auto& transform = m_layerTransforms.combined;
    // A mask counts when its contents are known not to have changed.
    auto* mask = m_state.maskLayer.get();
    bool maskCachable = !mask || (mask->m_children.isEmpty() && !mask->m_contentsLayer && !mask->m_state.maskLayer
        && (!mask->m_backingStore || (mask->m_backingStore->contentVersionHaiku() && mask->m_backingStore->isCompleteHaiku())));
    bool cachable = enabled && hasFilters() && m_children.isEmpty() && maskCachable && !m_state.replicaLayer
        && !options.replicaLayer && !options.backdropLayer && options.transform.isIdentity() && !m_animations.hasRunningAnimations()
        && transform.isAffine() && !transform.b() && !transform.c();
    if (!cachable) {
        m_backdropCacheHaiku = nullptr;
        return false;
    }
    // The surface the backdrop is painted into, as paintSelfChildrenFilterAndMask()
    // makes it: the layer and its filters' reach, in the clip.
    auto rects = computeConsolidatedOverlapRegionRects(options);
    IntSize maxTextureSize = options.textureMapper.maxTextureSize();
    if (rects.size() != 1 || rects[0].isEmpty() || rects[0].width() > maxTextureSize.width() || rects[0].height() > maxTextureSize.height()
        || double(rects[0].width()) * rects[0].height() > 4e6) {
        m_backdropCacheHaiku = nullptr;
        return false;
    }
    IntRect rect = rects[0];
    // Changes are seen in the view only: the layer must be in it (its
    // filters' reach may go past the view's edge).
    if (!s_damageBoundsHaiku.contains(enclosingIntRect(transform.mapRect(layerRect())))) {
        m_backdropCacheHaiku = nullptr;
        return false;
    }

    auto& cache = m_backdropCacheHaiku;
    // A surface made under a smaller clip (a composition that drew only
    // what changed) holds only that part.
    bool reusable = cache && cache->texture && cache->rect.contains(rect) && cache->transform == transform
        && cache->size == m_state.size && cache->filters == m_currentFilters
        && cache->checkedThrough == s_frameSerialHaiku && s_lastUnknownFrameHaiku <= cache->createdSerial
        && cache->maskBackingStore == (mask ? mask->m_backingStore : nullptr)
        && cache->maskVersion == (mask && mask->m_backingStore ? mask->m_backingStore->contentVersionHaiku() : 0)
        && cache->maskTransform == (mask ? mask->m_layerTransforms.combined : TransformationMatrix())
        && cache->maskSize == (mask ? mask->m_state.size : FloatSize());
    TextureMapper::noteBackdropCacheHaiku(reusable);
    if (TextureMapper::tracesDrawsHaiku() && !reusable) {
        const char* reason = !cache ? "new or changed under it" : !cache->rect.contains(rect) ? "larger clip" : cache->transform != transform ? "moved"
            : cache->checkedThrough != s_frameSerialHaiku ? "not checked" : s_lastUnknownFrameHaiku > cache->createdSerial ? "damage unknown" : "layer, filter or mask";
        std::fprintf(stderr, "Summit draw trace: backdrop cache layer=%u again=%s rect=%d,%d %dx%d\n", traceIdHaiku(this), reason, rect.x(), rect.y(), rect.width(), rect.height());
    }
    if (reusable) {
        recordBackdropTile(options, *this, *cache->texture, cache->rect);
        commitSurface(options, *cache->texture, cache->rect, options.opacity, PLUS_LIGHTER_HAIKU);
        return true;
    }

    auto surface = acquireSurfaceHaiku(rect.size());
    {
        SetForScope scopedSurface(options.surface, surface.ptr());
        SetForScope scopedOffset(options.offset, -toIntSize(rect.location()));
        SetForScope scopedOpacity(options.opacity, 1);
        paintIntoSurface(options);
        surface = Ref { *options.surface };
    }
    if (!cache)
        cache = makeUnique<BackdropCacheHaiku>();
    cache->texture = surface.ptr();
    cache->rect = rect;
    cache->transform = transform;
    cache->size = m_state.size;
    cache->filters = m_currentFilters;
    cache->createdSerial = cache->checkedThrough = s_frameSerialHaiku;
    cache->maskBackingStore = mask ? mask->m_backingStore : nullptr;
    cache->maskVersion = mask && mask->m_backingStore ? mask->m_backingStore->contentVersionHaiku() : 0;
    cache->maskTransform = mask ? mask->m_layerTransforms.combined : TransformationMatrix();
    cache->maskSize = mask ? mask->m_state.size : FloatSize();
    recordBackdropTile(options, *this, surface.get(), rect);
    commitSurface(options, surface.get(), rect, options.opacity, PLUS_LIGHTER_HAIKU);
    return true;
}
#endif

void TextureMapperLayer::paintSelfChildrenFilterAndMask(TextureMapperPaintOptions& options)
{
#if USE(SUMMIT)
    if (paintFilteredFromCacheHaiku(options))
        return;
    if (paintBackdropFromCacheHaiku(options))
        return;
#endif
    IntSize maxTextureSize = options.textureMapper.maxTextureSize();
    for (auto& rect : computeConsolidatedOverlapRegionRects(options)) {
        for (int x = rect.x(); x < rect.maxX(); x += maxTextureSize.width()) {
            for (int y = rect.y(); y < rect.maxY(); y += maxTextureSize.height()) {
                IntRect tileRect(IntPoint(x, y), maxTextureSize);
                tileRect.intersect(rect);

                paintSelfAndChildrenWithIntermediateSurface(options, tileRect);
            }
        }
    }
}

void TextureMapperLayer::applyMask(TextureMapperPaintOptions& options)
{
    options.textureMapper.setMaskMode(true);
    paintSelf(options);
    options.textureMapper.setMaskMode(false);
}

#if USE(SUMMIT)
// Filter values are in the layer's CSS pixels, but intermediate surfaces are
// painted in the root's device pixels, so at 200% a composited blur(15px) came
// out like blur(7.5px) (YouTube's blurred thumbnail behind the player, and
// every backdrop-filter). Scale the blurs and shadows by the layer's scale.
static FilterOperations filtersInSurfacePixelsHaiku(const FilterOperations& filters, const TransformationMatrix& toSurface)
{
    double scale = std::sqrt(std::hypot(toSurface.m11(), toSurface.m12()) * std::hypot(toSurface.m21(), toSurface.m22()));
    if (!std::isfinite(scale) || scale <= 0 || std::abs(scale - 1) < 0.01)
        return filters;
    bool changed = false;
    Vector<Ref<FilterOperation>> scaled;
    for (auto& operation : filters) {
        if (auto* blur = dynamicDowncast<BlurFilterOperation>(operation.get())) {
            scaled.append(BlurFilterOperation::create(blur->stdDeviation() * scale));
            changed = true;
        } else if (auto* shadow = dynamicDowncast<DropShadowFilterOperation>(operation.get())) {
            scaled.append(DropShadowFilterOperation::create(shadow->color(), IntPoint(std::lround(shadow->x() * scale), std::lround(shadow->y() * scale)),
                static_cast<int>(std::lround(shadow->stdDeviation() * scale))));
            changed = true;
        } else
            scaled.append(operation.copyRef());
    }
    return changed ? FilterOperations { WTF::move(scaled) } : filters;
}
#endif

void TextureMapperLayer::paintIntoSurface(TextureMapperPaintOptions& options)
{
    options.textureMapper.bindSurface(options.surface.get());
    if (m_isBackdrop) {
        SetForScope scopedTransform(options.transform, TransformationMatrix());
        SetForScope scopedReplicaLayer(options.replicaLayer, nullptr);
        SetForScope scopedBackdropLayer(options.backdropLayer, this);
#if USE(SUMMIT)
        SetForScope scopedReachedBackdropTarget(options.reachedBackdropTarget, false);
#endif
        backdropRootLayer().paintSelfAndChildren(options);
    } else
        paintSelfAndChildren(options);

    bool hasMask = !!m_state.maskLayer;
    bool hasReplicaMask = options.replicaLayer == this && m_state.replicaLayer->m_state.maskLayer;
    bool defersLastFilterPass = !hasMask && !hasReplicaMask;
#if USE(SUMMIT)
    options.surface = options.textureMapper.applyFilters(options.surface, filtersInSurfacePixelsHaiku(m_currentFilters, m_layerTransforms.combined), defersLastFilterPass, m_isBackdrop);
#else
    options.surface = options.textureMapper.applyFilters(options.surface, m_currentFilters, defersLastFilterPass, m_isBackdrop);
#endif
    options.textureMapper.bindSurface(options.surface.get());
    if (hasMask)
        m_state.maskLayer->applyMask(options);
    if (hasReplicaMask)
        m_state.replicaLayer->m_state.maskLayer->applyMask(options);
}

static void commitSurface(TextureMapperPaintOptions& options, BitmapTexture& surface, const IntRect& rect, float opacity, bool additive)
{
    IntRect targetRect(rect);
    targetRect.move(options.offset);
    options.textureMapper.bindSurface(options.surface.get());
#if USE(SUMMIT)
    options.textureMapper.setAdditiveBlendingHaiku(additive);
    options.textureMapper.drawTexture(surface, targetRect, { }, opacity);
    options.textureMapper.setAdditiveBlendingHaiku(false);
#else
    UNUSED_PARAM(additive);
    options.textureMapper.drawTexture(surface, targetRect, { }, opacity);
#endif
}

#if USE(SUMMIT)
// Intermediate surfaces are drawn at whole pixels (commitSurface()) with
// TextureMapper::drawTexture(), which samples only their size's part of a
// larger texture: they come from the pool's buckets, so a group or a
// filtered layer whose surface changes size by a pixel or two (a fractional
// move, an animated size, the part in view while scrolling) reuses textures
// instead of making one each frame. (A flattened 3D layer's surfaces are
// drawn transformed, and keep exact sizes.)
static Ref<BitmapTexture> acquireSurfaceHaiku(const IntSize& size)
{
    return BitmapTexturePool::singleton().acquireBucketedTextureHaiku(size, { BitmapTexture::Flags::SupportsAlpha });
}
#endif

void TextureMapperLayer::paintWithIntermediateSurface(TextureMapperPaintOptions& options, const IntRect& rect)
{
#if USE(SUMMIT)
    auto surface = acquireSurfaceHaiku(rect.size());
#else
    auto surface = BitmapTexturePool::singleton().acquireTexture(rect.size(), { BitmapTexture::Flags::SupportsAlpha });
#endif
    {
        SetForScope scopedSurface(options.surface, surface.ptr());
        SetForScope scopedOffset(options.offset, -toIntSize(rect.location()));
        SetForScope scopedOpacity(options.opacity, 1);

        options.textureMapper.bindSurface(options.surface.get());

        paintSelfChildrenReplicaFilterAndMask(options);
    }

    commitSurface(options, surface.get(), rect, options.opacity, PLUS_LIGHTER_HAIKU);
}

void TextureMapperLayer::paintSelfAndChildrenWithIntermediateSurface(TextureMapperPaintOptions& options, const IntRect& rect)
{
#if USE(SUMMIT)
    auto surface = acquireSurfaceHaiku(rect.size());
#else
    auto surface = BitmapTexturePool::singleton().acquireTexture(rect.size(), { BitmapTexture::Flags::SupportsAlpha });
#endif
    {
        SetForScope scopedSurface(options.surface, surface.ptr());
        SetForScope scopedOffset(options.offset, -toIntSize(rect.location()));
        SetForScope scopedOpacity(options.opacity, 1);

        paintIntoSurface(options);
        surface = Ref { *options.surface };
    }

#if USE(SUMMIT)
    if (m_isBackdrop)
        recordBackdropTile(options, *this, surface.get(), rect);
#endif
    commitSurface(options, surface.get(), rect, options.opacity, PLUS_LIGHTER_HAIKU);
}

void TextureMapperLayer::paintSelfChildrenReplicaFilterAndMask(TextureMapperPaintOptions& options)
{
#if USE(SUMMIT)
    if (drawsNothingHaiku())
        return;
#endif
    bool hasFilterOrMask = [&] {
        if (hasFilters())
            return true;
        if (m_state.maskLayer)
            return true;
        if (m_state.replicaLayer && m_state.replicaLayer->m_state.maskLayer)
            return true;
        return false;
    }();
    if (hasFilterOrMask) {
        if (m_state.replicaLayer) {
            SetForScope scopedReplicaLayer(options.replicaLayer, this);
            SetForScope scopedTransform(options.transform, options.transform);
            options.transform.multiply(replicaTransform());
            paintSelfChildrenFilterAndMask(options);
        }
        paintSelfChildrenFilterAndMask(options);
    } else
        paintSelfAndChildrenWithReplica(options);
}

#if USE(SUMMIT)
// Whether what this layer, drawn through an intermediate surface, would
// draw into the target is all hidden by what is drawn after it.
bool TextureMapperLayer::isSubtreeOccludedHaiku(TextureMapperPaintOptions& options)
{
    if (!m_surfaceOrderHaiku || s_occludersHaiku.isEmpty() || !options.offset.isZero() || !options.transform.isIdentity()
        || options.replicaLayer || options.backdropLayer)
        return false;
    // Occluders are noted in paint order.
    if (s_occludersHaiku.last().stage <= 2 * m_surfaceOrderHaiku + 1)
        return false;
    FloatRect drawn;
    if (!addDrawnBoundsHaiku(drawn))
        return false;
    // Surfaces go at whole pixels (rounded out).
    drawn.inflate(1);
    drawn.intersect(FloatRect(options.textureMapper.clipBounds()));
    if (drawn.isEmpty() || !isOccludedAtStageHaiku(drawn, 2 * m_surfaceOrderHaiku + 1))
        return false;
    TextureMapper::noteCulledHaiku(drawn);
    return true;
}
#endif

void TextureMapperLayer::paintRecursive(TextureMapperPaintOptions& options)
{
#if USE(SUMMIT)
    if (options.reachedBackdropTarget)
        return;
#endif
    if (!isVisible())
        return;
#if PLATFORM(HAIKU)
    const bool tracePaint = traceLayerPaint() && m_parent;
    const bigtime_t startedAt = tracePaint ? system_time() : 0;
    auto reportPaint = makeScopeExit([&] {
        if (!tracePaint)
            return;
        const bigtime_t elapsed = system_time() - startedAt;
        if (elapsed >= 10000)
            std::fprintf(stderr, "Summit layer paint branch: at=%lld total=%.1f id=%u children=%zu flat=%d blend=%d\n",
                static_cast<long long>(startedAt), elapsed / 1000.0, m_id, m_children.size(), isFlattened(), shouldBlend());
    });
#endif

#if USE(SUMMIT)
    if (m_surfaceOrderHaiku && isSubtreeOccludedHaiku(options))
        return;
#endif

    SetForScope scopedOpacity(options.opacity, options.opacity * m_currentOpacity);

    if (preserves3D())
        paintWith3DRenderingContext(options);
    else if (isFlattened())
        paintFlattened(options);
    else if (shouldBlend())
        paintUsingOverlapRegions(options);
    else
        paintSelfChildrenReplicaFilterAndMask(options);
}

void TextureMapperLayer::paintFlattened(TextureMapperPaintOptions& options)
{
    // If painting a backdrop for a flattened layer, processing should stop here.
    // Only the elements up to the flattened layer need to be painted into the backdrop buffer.
    if (m_state.backdropLayer && m_state.backdropLayer == options.backdropLayer) {
#if USE(SUMMIT)
        options.reachedBackdropTarget = true;
#endif
        return;
    }

#if USE(SUMMIT)
    if (m_state.backdropLayer)
#else
    if (m_state.backdropLayer && !options.backdropLayer)
#endif
        paintBackdrop(options);

    if (m_flattenedLayer->needsUpdate()) {
        SetForScope scopedOffset(options.offset, IntSize());
        SetForScope scopedTransform(options.transform, TransformationMatrix());
        SetForScope scopedCombinedTransform(m_layerTransforms.combined, TransformationMatrix());
        SetForScope scopedBackdropLayer(m_state.backdropLayer, nullptr);

        m_flattenedLayer->update(options, [&](TextureMapperPaintOptions& options) {
            paintIntoSurface(options);
        });
    }

    paintSelf(options);
}

void TextureMapperLayer::paintWith3DRenderingContext(TextureMapperPaintOptions& options)
{
    Vector<TextureMapperLayer*> layers;
    collect3DRenderingContextLayers(layers);

    TextureMapperLayer3DRenderingContext context;
    context.paint(options.textureMapper, layers, [&](TextureMapperLayer* layer, const ClipPath& clipPath) {
        if (!clipPath.isEmpty())
            options.textureMapper.beginClip(layer->toSurfaceTransform(), clipPath);

        if (layer->preserves3D())
            layer->paintSelf(options);
        else
            layer->paintRecursive(options);

        if (!clipPath.isEmpty())
            options.textureMapper.endClip();
    });
}

void TextureMapperLayer::collect3DRenderingContextLayers(Vector<TextureMapperLayer*>& layers)
{
    if (preserves3D() || isLeafOf3DRenderingContext()) {
        bool hasVisualContent = m_backingStore || m_contentsLayer
            || (m_state.backgroundColor.isValid() && m_state.backgroundColor.isVisible())
            || (m_state.solidColor.isValid() && m_state.solidColor.isVisible())
            || hasFilters() || hasBackdrop();

        // Add layers to 3d rendering context only if they get actually painted.
        if (isVisible() && (hasVisualContent || (isLeafOf3DRenderingContext() && !m_children.isEmpty())))
            layers.append(this);

        // Stop recursion on 3d rendering context leaf
        if (isLeafOf3DRenderingContext())
            return;
    }

    for (auto* child : m_children)
        child->collect3DRenderingContextLayers(layers);
}

void TextureMapperLayer::setChildren(const Vector<TextureMapperLayer*>& newChildren)
{
#if USE(SUMMIT) && ENABLE(DAMAGE_TRACKING)
    // A layer that comes in under this one (new, or moved from elsewhere, as
    // a view transition moves an element's layer under its
    // ::view-transition-new() when that is created again) is damaged where it
    // now is: nothing else damages it, so it stayed off screen until
    // something else changed there (pseudo-rendering-invalidation, #182).
    Vector<TextureMapperLayer*> arriving;
    if (m_damagePropagationEnabled) {
        for (auto* child : newChildren) {
            if (child->m_parent != this)
                arriving.append(child);
        }
    }
#endif
    removeAllChildren();
    for (auto* child : newChildren)
        addChild(child);
#if USE(SUMMIT) && ENABLE(DAMAGE_TRACKING)
    for (auto* child : arriving)
        child->damageWholeSubtreeHaiku();
#endif
}

void TextureMapperLayer::addChild(TextureMapperLayer* childLayer)
{
    ASSERT(childLayer != this);

    if (childLayer->m_parent)
        childLayer->removeFromParent();

    childLayer->m_parent = this;
    m_children.append(childLayer);
}

#if ENABLE(DAMAGE_TRACKING)
void TextureMapperLayer::collectDamageFromLayerAboutToBeRemoved(TextureMapperLayer& node)
{
    if (node.m_previousLayerRectInGlobalCoordinateSpace) {
        ASSERT(m_damageInGlobalCoordinateSpace);
        m_damageInGlobalCoordinateSpace->add(*node.m_previousLayerRectInGlobalCoordinateSpace);
    }

    for (const auto& child : node.m_children)
        collectDamageFromLayerAboutToBeRemoved(*child);
}
#endif

void TextureMapperLayer::removeFromParent()
{
    if (m_parent) {
        size_t index = m_parent->m_children.find(this);
        ASSERT(index != notFound);
        m_parent->m_children.removeAt(index);
#if ENABLE(DAMAGE_TRACKING)
        if (m_parent->m_damagePropagationEnabled)
            collectDamageFromLayerAboutToBeRemoved(*this);
#endif
    }

    m_parent = nullptr;
}

void TextureMapperLayer::removeAllChildren()
{
    auto oldChildren = WTF::move(m_children);
    for (auto* child : oldChildren)
        child->m_parent = nullptr;
}

void TextureMapperLayer::setMaskLayer(TextureMapperLayer* maskLayer)
{
    if (maskLayer) {
        maskLayer->m_effectTarget = m_isReplica ? m_effectTarget : *this;
        m_state.maskLayer = *maskLayer;
    } else
        m_state.maskLayer = nullptr;
}

void TextureMapperLayer::setReplicaLayer(TextureMapperLayer* replicaLayer)
{
    if (replicaLayer) {
        replicaLayer->m_isReplica = true;
        replicaLayer->m_effectTarget = *this;
        m_state.replicaLayer = *replicaLayer;
    } else
        m_state.replicaLayer = nullptr;
}

void TextureMapperLayer::setBackdropLayer(TextureMapperLayer* backdropLayer)
{
    if (backdropLayer) {
        backdropLayer->m_isBackdrop = true;
        backdropLayer->m_effectTarget = *this;
        m_state.backdropLayer = *backdropLayer;
    } else
        m_state.backdropLayer = nullptr;
}

void TextureMapperLayer::setBackdropFiltersRect(const FloatRoundedRect& backdropFiltersRect)
{
    m_state.backdropFiltersRect = backdropFiltersRect;
}

void TextureMapperLayer::setPosition(const FloatPoint& position)
{
    m_state.pos = position;
}

void TextureMapperLayer::setBoundsOrigin(const FloatPoint& boundsOrigin)
{
    m_state.boundsOrigin = boundsOrigin;
}

void TextureMapperLayer::setSize(const FloatSize& size)
{
#if ENABLE(DAMAGE_TRACKING)
    if (m_damagePropagationEnabled && m_state.size != size) {
        m_state.size = size;
        damageWholeLayerIncludingItsRectFromPreviousFrame();
        return;
    }
#endif
    m_state.size = size;
}

void TextureMapperLayer::setAnchorPoint(const FloatPoint3D& anchorPoint)
{
    m_state.anchorPoint = anchorPoint;
}

void TextureMapperLayer::setPreserves3D(bool preserves3D)
{
    m_state.preserves3D = preserves3D;
}

void TextureMapperLayer::setTransform(const TransformationMatrix& transform)
{
    m_state.transform = transform;
}

void TextureMapperLayer::setChildrenTransform(const TransformationMatrix& childrenTransform)
{
    m_state.childrenTransform = childrenTransform;
}

void TextureMapperLayer::setContentsRect(const FloatRect& contentsRect)
{
    m_state.contentsRect = contentsRect;
}

void TextureMapperLayer::setContentsTileSize(const FloatSize& size)
{
    m_state.contentsTileSize = size;
}

void TextureMapperLayer::setContentsTilePhase(const FloatSize& phase)
{
    m_state.contentsTilePhase = phase;
}

void TextureMapperLayer::setContentsClippingRect(const FloatRoundedRect& contentsClippingRect)
{
    m_state.contentsClippingRect = contentsClippingRect;
}

void TextureMapperLayer::setContentsRectClipsDescendants(bool clips)
{
    m_state.contentsRectClipsDescendants = clips;
}

void TextureMapperLayer::setMasksToBounds(bool masksToBounds)
{
    m_state.masksToBounds = masksToBounds;
}

void TextureMapperLayer::setDrawsContent(bool drawsContent)
{
    m_state.drawsContent = drawsContent;
}

void TextureMapperLayer::setContentsVisible(bool contentsVisible)
{
    m_state.contentsVisible = contentsVisible;
}

void TextureMapperLayer::setContentsOpaque(bool contentsOpaque)
{
    m_state.contentsOpaque = contentsOpaque;
}

void TextureMapperLayer::setBackfaceVisibility(bool backfaceVisibility)
{
    m_state.backfaceVisibility = backfaceVisibility;
}

void TextureMapperLayer::setOpacity(float opacity)
{
#if ENABLE(DAMAGE_TRACKING)
    if (m_damagePropagationEnabled && m_state.opacity != opacity) {
#if USE(SUMMIT)
        damageWholeSubtreeHaiku();
#else
        damageWholeLayer();
#endif
    }
#endif
    m_state.opacity = opacity;
}

#if USE(SUMMIT)
void TextureMapperLayer::setBlendMode(BlendMode blendMode)
{
#if ENABLE(DAMAGE_TRACKING)
    if (m_damagePropagationEnabled && m_state.blendMode != blendMode)
        damageWholeSubtreeHaiku();
#endif
    m_state.blendMode = blendMode;
}
#endif

void TextureMapperLayer::setShowDebugBorder(bool showDebugBorder)
{
#if ENABLE(DAMAGE_TRACKING)
    if (m_damagePropagationEnabled && m_state.showDebugBorders != showDebugBorder)
        damageWholeLayer();
#endif
    m_state.showDebugBorders = showDebugBorder;
}

void TextureMapperLayer::setDebugBorderColor(Color debugBorderColor)
{
#if ENABLE(DAMAGE_TRACKING)
    if (m_damagePropagationEnabled && m_state.showDebugBorders && m_state.debugBorderColor != debugBorderColor)
        damageWholeLayer();
#endif
    m_state.debugBorderColor = debugBorderColor;
}

void TextureMapperLayer::setDebugBorderWidth(float debugBorderWidth)
{
#if ENABLE(DAMAGE_TRACKING)
    if (m_damagePropagationEnabled && m_state.showDebugBorders && m_state.debugBorderWidth != debugBorderWidth)
        damageWholeLayer();
#endif
    m_state.debugBorderWidth = debugBorderWidth;
}

void TextureMapperLayer::setShowRepaintCounter(bool showRepaintCounter)
{
#if ENABLE(DAMAGE_TRACKING)
    if (m_damagePropagationEnabled && m_state.showRepaintCounter != showRepaintCounter)
        damageWholeLayer();
#endif
    m_state.showRepaintCounter = showRepaintCounter;
}

void TextureMapperLayer::setRepaintCount(int repaintCount)
{
#if ENABLE(DAMAGE_TRACKING)
    if (m_damagePropagationEnabled && m_state.showRepaintCounter && m_state.repaintCount != repaintCount)
        damageWholeLayer();
#endif
    m_state.repaintCount = repaintCount;
}

void TextureMapperLayer::setSolidColor(const Color& color)
{
#if ENABLE(DAMAGE_TRACKING)
    if (m_damagePropagationEnabled && m_state.solidColor != color)
        damageWholeLayer();
#endif
    m_state.solidColor = color;
}

void TextureMapperLayer::setBackgroundColor(const Color& color)
{
    m_state.backgroundColor = color;
}

void TextureMapperLayer::setFilters(const FilterOperations& filters)
{
    m_state.filters = filters;
#if USE(SUMMIT) && ENABLE(DAMAGE_TRACKING)
    // For SUMMIT_FILTER_LAYER_DAMAGE=changed.
    if (m_damagePropagationEnabled)
        damageWholeLayer();
#endif
}

void TextureMapperLayer::setContentsLayer(TextureMapperPlatformLayer* platformLayer)
{
    m_contentsLayer = platformLayer;
}

void TextureMapperLayer::setAnimations(const TextureMapperAnimations& animations)
{
    m_animations = animations;
}

void TextureMapperLayer::setBackingStore(TextureMapperBackingStore* backingStore)
{
    m_backingStore = backingStore;
}

#if USE(COORDINATED_GRAPHICS)
void TextureMapperLayer::setAnimatedBackingStoreClient(CoordinatedAnimatedBackingStoreClient* client)
{
    m_animatedBackingStoreClient = client;
}
#endif

bool TextureMapperLayer::descendantsOrSelfHaveRunningAnimations() const
{
    if (m_animations.hasRunningAnimations())
        return true;

    return std::ranges::any_of(m_children,
        [](TextureMapperLayer* child) {
            return child->descendantsOrSelfHaveRunningAnimations();
        });
}

bool TextureMapperLayer::applyAnimationsRecursively(MonotonicTime time)
{
    bool hasRunningAnimations = syncAnimations(time);
    if (m_state.replicaLayer)
        hasRunningAnimations |= m_state.replicaLayer->applyAnimationsRecursively(time);
    if (m_state.backdropLayer)
        hasRunningAnimations |= m_state.backdropLayer->syncAnimations(time);
    for (auto* child : m_children)
        hasRunningAnimations |= child->applyAnimationsRecursively(time);
    return hasRunningAnimations;
}

bool TextureMapperLayer::syncAnimations(MonotonicTime time)
{
    TextureMapperAnimation::ApplicationResult applicationResults;
    m_animations.apply(applicationResults, time);

    m_layerTransforms.localTransform = applicationResults.transform.value_or(m_state.transform);
#if ENABLE(DAMAGE_TRACKING)
    if (m_damagePropagationEnabled && m_currentOpacity != applicationResults.opacity.value_or(m_state.opacity)) {
#if USE(SUMMIT)
        damageWholeSubtreeHaiku();
#else
        damageWholeLayer();
#endif
        if (m_currentOpacity >= s_opacityVisibilityThreshold && applicationResults.opacity.value_or(m_state.opacity) < s_opacityVisibilityThreshold)
            m_collectDamageDespiteBeingInvisible = true;
    }
#endif
    m_currentOpacity = applicationResults.opacity.value_or(m_state.opacity);
    m_currentFilters = applicationResults.filters.value_or(m_state.filters);

#if USE(COORDINATED_GRAPHICS)
    // Calculate localTransform 50ms in the future.
    TextureMapperAnimation::ApplicationResult futureApplicationResults;
    m_animations.apply(futureApplicationResults, time + 50_ms, TextureMapperAnimation::KeepInternalState::Yes);
    m_layerTransforms.futureLocalTransform = futureApplicationResults.transform.value_or(m_layerTransforms.localTransform);
#endif

    // If the layer is invisible because of opacity and there's no opacity animation, the content won't
    // be visible ever, so triggering repaints doesn't make sense.
    if (!m_state.opacity && !applicationResults.opacity)
        return false;

    return applicationResults.hasRunningAnimations;
}

FloatRect TextureMapperLayer::effectiveLayerRect() const
{
    if (isFlattened())
        return m_flattenedLayer->layerRect();

    if (isLeafOf3DRenderingContext() && !m_children.isEmpty()) {
        // If leaf has children but no 3D transformation then it doesn't get flattened surface.
        // However, from 3D rendering context/BSP calculation point of view the effective
        // layer area is still the same as it would be flattened.
        Region layerRegion;
        computeFlattenedRegion(layerRegion, true);
        return layerRegion.bounds();
    }

    return layerRect();
}

}
