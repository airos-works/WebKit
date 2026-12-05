/*
 * Copyright (C) 2004, 2005, 2006, 2008 Nikolas Zimmermann <zimmermann@kde.org>
 * Copyright (C) 2004, 2005, 2006 Rob Buis <buis@kde.org>
 * Copyright (C) 2018-2019 Apple Inc. All rights reserved.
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

#pragma once

#include "SVGGeometryElement.h"
#include "SVGNames.h"
#include <wtf/TZoneMalloc.h>

namespace WebCore {

class SVGRectElement final : public SVGGeometryElement {
    WTF_MAKE_TZONE_ALLOCATED(SVGRectElement);
    WTF_OVERRIDE_DELETE_FOR_CHECKED_PTR(SVGRectElement);
public:
    static Ref<SVGRectElement> create(const QualifiedName&, Document&);

    const SVGLengthValue& x() const LIFETIME_BOUND { return m_x->currentValue(); }
    const SVGLengthValue& y() const LIFETIME_BOUND { return m_y->currentValue(); }
    const SVGLengthValue& width() const LIFETIME_BOUND { return m_width->currentValue(); }
    const SVGLengthValue& height() const LIFETIME_BOUND { return m_height->currentValue(); }
#if USE(SUMMIT)
    const SVGLengthValue& rx() const LIFETIME_BOUND { return m_rx ? m_rx->currentValue() : defaultRadius(SVGLengthMode::Width); }
    const SVGLengthValue& ry() const LIFETIME_BOUND { return m_ry ? m_ry->currentValue() : defaultRadius(SVGLengthMode::Height); }
#else
    const SVGLengthValue& rx() const LIFETIME_BOUND { return m_rx->currentValue(); }
    const SVGLengthValue& ry() const LIFETIME_BOUND { return m_ry->currentValue(); }
#endif

    SVGAnimatedLength& xAnimated() LIFETIME_BOUND { return m_x; }
    SVGAnimatedLength& yAnimated() LIFETIME_BOUND { return m_y; }
    SVGAnimatedLength& widthAnimated() LIFETIME_BOUND { return m_width; }
    SVGAnimatedLength& heightAnimated() LIFETIME_BOUND { return m_height; }
#if USE(SUMMIT)
    SVGAnimatedLength& rxAnimated() LIFETIME_BOUND { return ensureRadius(m_rx, SVGLengthMode::Width); }
    SVGAnimatedLength& ryAnimated() LIFETIME_BOUND { return ensureRadius(m_ry, SVGLengthMode::Height); }
#else
    SVGAnimatedLength& rxAnimated() LIFETIME_BOUND { return m_rx; }
    SVGAnimatedLength& ryAnimated() LIFETIME_BOUND { return m_ry; }
#endif

    using PropertyRegistry = SVGPropertyOwnerRegistry<SVGRectElement, SVGGeometryElement>;

    NODELETE SVGAnimatedPropertyBase* propertyForAttribute(const QualifiedName&) const;

private:
    SVGRectElement(const QualifiedName&, Document&);

    void attributeChanged(const QualifiedName&, const AtomString& oldValue, const AtomString& newValue, AttributeModificationReason) final;
    void svgAttributeChanged(const QualifiedName&) final;

    bool isValid() const final { return SVGTests::isValid(); }
    bool selfHasRelativeLengths() const final { return true; }

    RenderPtr<RenderElement> createElementRenderer(UniqueRef<Style::ComputedStyle>&&, const RenderTreePosition&) final;

    const Ref<SVGAnimatedLength> m_x { SVGAnimatedLength::create(this, SVGLengthMode::Width) };
    const Ref<SVGAnimatedLength> m_y { SVGAnimatedLength::create(this, SVGLengthMode::Height) };
    const Ref<SVGAnimatedLength> m_width { SVGAnimatedLength::create(this, SVGLengthMode::Width) };
    const Ref<SVGAnimatedLength> m_height { SVGAnimatedLength::create(this, SVGLengthMode::Height) };
#if USE(SUMMIT)
    // The corner radii are made when something needs them as properties: an
    // rx/ry attribute, script (rect.rx), an animation. Most rectangles have
    // neither, and these were 4 of the 12 allocations of every <rect> (#298).
    // An untouched radius reads as the default value without making it.
    friend class SVGRectRadiusAccessor;
    static const SVGLengthValue& defaultRadius(SVGLengthMode);
    SVGAnimatedLength& ensureRadius(RefPtr<SVGAnimatedLength>&, SVGLengthMode);

    RefPtr<SVGAnimatedLength> m_rx;
    RefPtr<SVGAnimatedLength> m_ry;
#else
    const Ref<SVGAnimatedLength> m_rx { SVGAnimatedLength::create(this, SVGLengthMode::Width) };
    const Ref<SVGAnimatedLength> m_ry { SVGAnimatedLength::create(this, SVGLengthMode::Height) };
#endif
};

} // namespace WebCore
