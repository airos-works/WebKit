/*
 * Copyright (C) 2024 Apple Inc. All rights reserved.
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
#include "RenderViewTransitionCapture.h"

#include "ImageOverlayController.h"
#include "ImageQualityController.h"
#include "NaturalDimensions.h"
#include "PaintInfo.h"
#include "RenderBoxInlines.h"
#include "RenderBoxModelObjectInlines.h"
#include "RenderLayer.h"
#include "RenderObjectInlines.h"
#include "StyleContain.h"
#include "StyleObjectViewBox.h"
#include <wtf/HexNumber.h>
#if USE(SUMMIT)
#include <cstdlib>
#include <cstring>
#endif
#include <wtf/TZoneMallocInlines.h>

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(RenderViewTransitionCapture);

RenderViewTransitionCapture::RenderViewTransitionCapture(Type type, Document& document, UniqueRef<Style::ComputedStyle>&& style, bool isRootElement)
    : RenderReplaced(type, document, WTF::move(style), { }, ReplacedFlag::IsViewTransitionCapture)
    , m_isRootElementCapture(isRootElement)
{
}

RenderViewTransitionCapture::~RenderViewTransitionCapture() = default;

#if USE(SUMMIT)
// SUMMIT_VIEW_TRANSITION_LIVE_ROOT=0: ::view-transition-new(root) is painted
// again into a new snapshot every frame of the transition, as upstream does.
static bool liveRootCaptureEnabledHaiku()
{
    static const bool enabled = [] {
        const char* value = getenv("SUMMIT_VIEW_TRANSITION_LIVE_ROOT");
        return !value || strcmp(value, "0");
    }();
    return enabled;
}
#endif

bool RenderViewTransitionCapture::canUseExistingLayers() const
{
#if USE(SUMMIT)
    // The clip forced on ::view-transition-new(root) is made by its descendant
    // clipping layer, which RenderLayerCompositor::clipsCompositingDescendants()
    // gives every clipped ::view-transition-new for the layers it hosts, so the
    // root can keep its live layers. Upstream falls back to painting a snapshot of
    // the whole page every frame for it: with the CPU tiles here, and filters
    // (YouTube's blurred ambient mode) painted in software when flattened,
    // that took 130-250 ms a frame.
    if (m_hostsClippedRootLayersHaiku)
        return style().objectViewBox().isNone();
#endif
    return !hasNonVisibleOverflow() && style().objectViewBox().isNone();
}

RefPtr<ImageBuffer> RenderViewTransitionCapture::image()
{
    if (!style().objectViewBox().isNone())
        return nullptr;
    return m_oldImage;
}

void RenderViewTransitionCapture::setImage(RefPtr<ImageBuffer> oldImage)
{
    m_oldImage = oldImage;
    if (hasLayer())
        protect(layer())->contentChanged(ContentChangeType::Image);
    if (parent())
        repaint();
}

RefPtr<NativeImage> RenderViewTransitionCapture::displayOnlyImage() const
{
    // FIXME: An object-view-box needs a source sub-rect, which GraphicsLayer cannot express, so such
    // a capture is painted, and shows nothing.
    if (!style().objectViewBox().isNone())
        return nullptr;
    return m_oldDisplayOnlyImage;
}

void RenderViewTransitionCapture::setDisplayOnlyImage(RefPtr<NativeImage>&& oldImage)
{
    if (m_oldDisplayOnlyImage == oldImage)
        return;

    m_oldDisplayOnlyImage = WTF::move(oldImage);
    if (hasLayer())
        protect(layer())->contentChanged(ContentChangeType::Image);
    if (parent())
        repaint();
}

bool RenderViewTransitionCapture::setCapturedSize(const LayoutSize& size, const LayoutRect& overflowRect, const LayoutPoint& layerToLayoutOffset)
{
    if (m_overflowRect == overflowRect && intrinsicSize() == size && m_layerToLayoutOffset == layerToLayoutOffset)
        return false;
    m_imageIntrinsicSize = size;
    setIntrinsicSize(size);
    m_overflowRect = overflowRect;
    m_layerToLayoutOffset = layerToLayoutOffset;
    return true;
}

void RenderViewTransitionCapture::intrinsicSizeChanged()
{
    if (intrinsicSize() == m_imageIntrinsicSize)
        return;
    setIntrinsicSize(m_imageIntrinsicSize);
    invalidateContentLogicalWidths();
    setNeedsLayout();
}

#if USE(SUMMIT)
FloatRect RenderViewTransitionCapture::snapshotImageRectHaiku() const
{
    FloatRect rect = m_localOverflowRect;
    RefPtr image = m_oldImage;
    if (!image)
        return rect;
    // The snapshot painted enclosingIntRect(overflow rect): its origin is the
    // overflow rect's, floored, and its size whole CSS pixels.
    FloatRect overflow = m_overflowRect;
    FloatSize inset { overflow.x() - std::floor(overflow.x()), overflow.y() - std::floor(overflow.y()) };
    inset.scale(m_scale.width(), m_scale.height());
    FloatSize size = image->logicalSize();
    size.scale(m_scale.width(), m_scale.height());
    rect.move(-inset);
    rect.setSize(size);
    return rect;
}
#endif

void RenderViewTransitionCapture::paintReplaced(PaintInfo& paintInfo, const LayoutPoint& paintOffset)
{
    auto& context = paintInfo.context();
    if (context.detectingContentfulPaint())
        return;

    RefPtr oldImage = m_oldImage;
    if (!oldImage)
        return;

    LayoutRect replacedContentRect = this->replacedContentRect();
    replacedContentRect.moveBy(paintOffset);

    auto viewBox = resolvedObjectViewBox(FloatSize(intrinsicSize()));

    // dstRect: where to draw on screen.
    // srcRect: which portion of the snapshot to draw (defaults to the full image).
#if USE(SUMMIT)
    // The whole image where it belongs, not squeezed into the overflow rect
    // (half a CSS pixel narrower at 2x: a 200 px box came out 199, #195).
    FloatRect dstRect = snapshotImageRectHaiku();
#else
    FloatRect dstRect = m_localOverflowRect;
#endif
    FloatRect srcRect = FloatRect { { }, FloatSize(oldImage->logicalSize()) };

    if (viewBox) {
        if (hasNonVisibleOverflow()) {
            // Clipped (e.g. contain: paint): map only the view-box region onto replacedContentRect.
            dstRect = FloatRect(replacedContentRect);
            srcRect = FloatRect(*viewBox);
        } else {
            // Overflow-visible: scale the full image so the view-box region maps onto replacedContentRect.
            dstRect = snapRectToDevicePixels(computePaintRectForObjectViewBox(replacedContentRect), document().deviceScaleFactor());
        }
    }

    InterpolationQualityMaintainer interpolationMaintainer(context, ImageQualityController::interpolationQualityFromStyle(style()));
    context.drawImageBuffer(*oldImage, dstRect, srcRect, { context.compositeOperation() });
}

void RenderViewTransitionCapture::layout()
{
    RenderReplaced::layout();
    // Move the overflow rect of the captured renderer into layout coords, and then scale/position so that the intrinsic size subset covers
    // our replaced content rect.
    m_localOverflowRect = m_overflowRect;
    m_localOverflowRect.moveBy(-m_layerToLayoutOffset);
    m_scale = { replacedContentRect().width().toFloat() / intrinsicSize().width().toFloat() , replacedContentRect().height().toFloat() / intrinsicSize().height().toFloat()  };
    m_localOverflowRect.scale(m_scale.width(), m_scale.height());
    m_localOverflowRect.moveBy(replacedContentRect().location());

    auto viewBox = resolvedObjectViewBox(FloatSize(intrinsicSize()));

    // For the clipped view-box case, don't expand visual overflow: the element clips to its
    // own border, and expanding would expose stale CA contents outside the painted area.
    if (viewBox && hasNonVisibleOverflow())
        return;

    LayoutRect overflowRect = m_localOverflowRect;
    if (viewBox)
        overflowRect.unite(computePaintRectForObjectViewBox(replacedContentRect()));
    addVisualOverflow(overflowRect);
}

void RenderViewTransitionCapture::updateFromStyle()
{
    RenderReplaced::updateFromStyle();

    // The ::view-transition-new(root) capture should hold exactly the snapshot containing
    // block without overflow, but can host layers that extend outside this area. Force overflow
    // clipping.
    // effectiveOverflowX/Y checks paintContainmentApplies(), which requires element() != null and
    // therefore always returns false for pseudo-elements. Check usedContain() directly so that
    // contain: paint on ::view-transition-old/new correctly triggers overflow clipping.
    bool clipsByStyle = effectiveOverflowX() != Overflow::Visible || effectiveOverflowY() != Overflow::Visible
        || style().usedContain().contains(Style::ContainValue::Paint);
    bool isNewRootCapture = m_isRootElementCapture && style().pseudoElementType() == PseudoElementType::ViewTransitionNew;
    if (clipsByStyle || isNewRootCapture)
        setHasNonVisibleOverflow();
#if USE(SUMMIT)
    m_hostsClippedRootLayersHaiku = isNewRootCapture && !clipsByStyle && liveRootCaptureEnabledHaiku();
#endif
}

void RenderViewTransitionCapture::styleDidChange(Style::Difference diff, const Style::ComputedStyle* oldStyle)
{
    RenderReplaced::styleDidChange(diff, oldStyle);

    if (oldStyle && (oldStyle->visibility() != style().visibility() || oldStyle->isForceHidden() != style().isForceHidden()) && hasLayer())
        layer()->setNeedsCompositingLayerConnection();
}

LayoutPoint RenderViewTransitionCapture::captureContentInset() const
{
    LayoutPoint location = m_localOverflowRect.location();
    location.moveBy(-visualOverflowRect().location());
    return location;
}

Node* RenderViewTransitionCapture::nodeForHitTest() const
{
    // The view transition pseudo-elements should hit-test to their originating element (the document element).
    return document().documentElement();
}

bool RenderViewTransitionCapture::paintsContent() const
{
    if (style().pseudoElementType() == PseudoElementType::ViewTransitionOld)
        return true;
    return !canUseExistingLayers();
}

String RenderViewTransitionCapture::debugDescription() const
{
    StringBuilder builder;

    builder.append(renderName(), " 0x"_s, hex(reinterpret_cast<uintptr_t>(this), Lowercase));

    builder.append(" ::view-transition-"_s, style().pseudoElementType() == PseudoElementType::ViewTransitionNew ? "new("_s : "old("_s);
    builder.append(style().pseudoElementNameArgument(), ')');
    return builder.toString();
}

NaturalDimensions RenderViewTransitionCapture::zoomedNaturalDimensions() const
{
    return NaturalDimensions::fixed(FloatSize { intrinsicSize() });
}

} // namespace WebCore
