/*
 * Copyright (C) 2004, 2005, 2006, 2008 Nikolas Zimmermann <zimmermann@kde.org>
 * Copyright (C) 2004, 2005, 2006, 2007 Rob Buis <buis@kde.org>
 * Copyright (C) 2014 Adobe Systems Incorporated. All rights reserved.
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

#include "config.h"
#include "SVGRectElement.h"

#include "LegacyRenderSVGRect.h"
#include "LegacyRenderSVGResource.h"
#include "NodeName.h"
#include "RenderSVGRect.h"
#include "SVGElementInlines.h"
#include "SVGElementTypeHelpers.h"
#include "SVGNames.h"
#include "SVGParsingError.h"
#include "SVGPropertyOwnerRegistry.h"
#include "Settings.h"
#include <wtf/TZoneMallocInlines.h>

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(SVGRectElement);

#if USE(SUMMIT)
// The registry's accessor for rx or ry, which may not exist yet: nothing to
// detach, synchronize or match until it does; animating it makes it.
class SVGRectRadiusAccessor final : public SVGMemberAccessor<SVGRectElement> {
public:
    using Member = RefPtr<SVGAnimatedLength> SVGRectElement::*;
    SVGRectRadiusAccessor(Member member, SVGLengthMode lengthMode)
        : m_member(member)
        , m_lengthMode(lengthMode)
    {
    }

private:
    SVGAnimatedLength* existing(const SVGRectElement& owner) const { return (owner.*m_member).get(); }
    SVGAnimatedLength& ensure(SVGRectElement& owner) const { return owner.ensureRadius(owner.*m_member, m_lengthMode); }

    void detach(const SVGRectElement& owner) const final
    {
        if (RefPtr property = existing(owner))
            property->detach();
    }
    bool isAnimatedProperty() const final { return true; }
    bool isAnimatedLength() const final { return true; }
    bool matches(const SVGRectElement& owner, const SVGAnimatedPropertyBase& animatedProperty) const final { return existing(owner) == &animatedProperty; }
    // Radii forbid negative values, like the SVGAnimatedLengthAccessor they replace.
    bool isBaseValOutOfRange(const SVGRectElement& owner) const final
    {
        RefPtr property = existing(owner);
        return property && property->baseVal()->value().valueInSpecifiedUnits() < 0;
    }
    void resetBaseVal(const SVGRectElement& owner) const final
    {
        if (RefPtr property = existing(owner))
            property->setBaseValInternal(SVGLengthValue(m_lengthMode));
    }
    std::optional<String> synchronize(const SVGRectElement& owner) const final
    {
        if (RefPtr property = existing(owner))
            return property->synchronize();
        return std::nullopt;
    }
    RefPtr<SVGAttributeAnimator> createAnimator(SVGRectElement& owner, const QualifiedName& attributeName, AnimationMode animationMode, CalcMode calcMode, bool isAccumulated, bool isAdditive) const final
    {
        Ref property = ensure(owner);
        SVGLengthMode lengthMode = property->baseVal()->value().lengthMode();
        return SVGAnimatedLengthAnimator::create(attributeName, property, animationMode, calcMode, isAccumulated, isAdditive, lengthMode);
    }
    void appendAnimatedInstance(SVGRectElement& owner, SVGAttributeAnimator& animator) const final
    {
        downcast<SVGAnimatedLengthAnimator>(animator).appendAnimatedInstance(ensure(owner));
    }

    Member m_member;
    SVGLengthMode m_lengthMode;
};

const SVGLengthValue& SVGRectElement::defaultRadius(SVGLengthMode lengthMode)
{
    static NeverDestroyed<SVGLengthValue> width { SVGLengthMode::Width };
    static NeverDestroyed<SVGLengthValue> height { SVGLengthMode::Height };
    return lengthMode == SVGLengthMode::Width ? width.get() : height.get();
}

SVGAnimatedLength& SVGRectElement::ensureRadius(RefPtr<SVGAnimatedLength>& radius, SVGLengthMode lengthMode)
{
    if (!radius)
        radius = SVGAnimatedLength::create(this, lengthMode);
    return *radius;
}
#endif

inline SVGRectElement::SVGRectElement(const QualifiedName& tagName, Document& document)
    : SVGGeometryElement(tagName, document, PropertyRegistry::singleton())
{
    ASSERT(hasTagName(SVGNames::rectTag));

    static bool didRegistration = false;
    if (!didRegistration) [[unlikely]] {
        didRegistration = true;
        PropertyRegistry::registerProperty<SVGNames::xAttr, &SVGRectElement::m_x>(SVGLengthMode::Width);
        PropertyRegistry::registerProperty<SVGNames::yAttr, &SVGRectElement::m_y>(SVGLengthMode::Height);
        PropertyRegistry::registerProperty<SVGNames::widthAttr, &SVGRectElement::m_width>(SVGLengthMode::Width, SVGLengthNegativeValuesMode::Forbid);
        PropertyRegistry::registerProperty<SVGNames::heightAttr, &SVGRectElement::m_height>(SVGLengthMode::Height, SVGLengthNegativeValuesMode::Forbid);
#if USE(SUMMIT)
        static NeverDestroyed<SVGRectRadiusAccessor> rxAccessor { &SVGRectElement::m_rx, SVGLengthMode::Width };
        static NeverDestroyed<SVGRectRadiusAccessor> ryAccessor { &SVGRectElement::m_ry, SVGLengthMode::Height };
        PropertyRegistry::registerPropertyAccessor(SVGNames::rxAttr, rxAccessor.get());
        PropertyRegistry::registerPropertyAccessor(SVGNames::ryAttr, ryAccessor.get());
#else
        PropertyRegistry::registerProperty<SVGNames::rxAttr, &SVGRectElement::m_rx>(SVGLengthMode::Width, SVGLengthNegativeValuesMode::Forbid);
        PropertyRegistry::registerProperty<SVGNames::ryAttr, &SVGRectElement::m_ry>(SVGLengthMode::Height, SVGLengthNegativeValuesMode::Forbid);
#endif
    }
}

Ref<SVGRectElement> SVGRectElement::create(const QualifiedName& tagName, Document& document)
{
    return adoptRef(*new SVGRectElement(tagName, document));
}

SVGAnimatedPropertyBase* SVGRectElement::propertyForAttribute(const QualifiedName& name) const
{
    if (name == SVGNames::xAttr)
        return m_x.ptr();
    if (name == SVGNames::yAttr)
        return m_y.ptr();
    if (name == SVGNames::widthAttr)
        return m_width.ptr();
    if (name == SVGNames::heightAttr)
        return m_height.ptr();
#if USE(SUMMIT)
    // Null for a radius not made yet: the registry then asks its accessor.
    if (name == SVGNames::rxAttr)
        return m_rx.get();
    if (name == SVGNames::ryAttr)
        return m_ry.get();
#else
    if (name == SVGNames::rxAttr)
        return m_rx.ptr();
    if (name == SVGNames::ryAttr)
        return m_ry.ptr();
#endif
    return nullptr;
}

void SVGRectElement::attributeChanged(const QualifiedName& name, const AtomString& oldValue, const AtomString& newValue, AttributeModificationReason attributeModificationReason)
{
    auto parseError = SVGParsingError::None;

    switch (name.nodeName()) {
    case AttributeNames::xAttr:
        Ref { m_x }->setBaseValInternal(SVGLengthValue::construct(SVGLengthMode::Width, newValue, parseError));
        break;
    case AttributeNames::yAttr:
        Ref { m_y }->setBaseValInternal(SVGLengthValue::construct(SVGLengthMode::Height, newValue, parseError));
        break;
#if USE(SUMMIT)
    // Removing an attribute that never made the radius leaves it the default.
    case AttributeNames::rxAttr:
        if (m_rx || !newValue.isNull())
            Ref { rxAnimated() }->setBaseValInternal(SVGLengthValue::construct(SVGLengthMode::Width, newValue, parseError, SVGLengthNegativeValuesMode::Forbid));
        break;
    case AttributeNames::ryAttr:
        if (m_ry || !newValue.isNull())
            Ref { ryAnimated() }->setBaseValInternal(SVGLengthValue::construct(SVGLengthMode::Height, newValue, parseError, SVGLengthNegativeValuesMode::Forbid));
        break;
#else
    case AttributeNames::rxAttr:
        Ref { m_rx }->setBaseValInternal(SVGLengthValue::construct(SVGLengthMode::Width, newValue, parseError, SVGLengthNegativeValuesMode::Forbid));
        break;
    case AttributeNames::ryAttr:
        Ref { m_ry }->setBaseValInternal(SVGLengthValue::construct(SVGLengthMode::Height, newValue, parseError, SVGLengthNegativeValuesMode::Forbid));
        break;
#endif
    case AttributeNames::widthAttr:
        Ref { m_width }->setBaseValInternal(SVGLengthValue::construct(SVGLengthMode::Width, newValue, parseError, SVGLengthNegativeValuesMode::Forbid));
        break;
    case AttributeNames::heightAttr:
        Ref { m_height }->setBaseValInternal(SVGLengthValue::construct(SVGLengthMode::Height, newValue, parseError, SVGLengthNegativeValuesMode::Forbid));
        break;
    default:
        break;
    }
    reportAttributeParsingError(parseError, name, newValue);
    SVGGeometryElement::attributeChanged(name, oldValue, newValue, attributeModificationReason);
}

void SVGRectElement::svgAttributeChanged(const QualifiedName& attrName)
{
    if (PropertyRegistry::isKnownAttribute(attrName)) {
        InstanceInvalidationGuard guard(*this);
        invalidatePresentationalHintStyle(attrName);
        invalidateResourceImageBuffersIfNeeded();
        return;
    }

    SVGGeometryElement::svgAttributeChanged(attrName);
}

RenderPtr<RenderElement> SVGRectElement::createElementRenderer(UniqueRef<Style::ComputedStyle>&& style, const RenderTreePosition&)
{
    if (document().settings().layerBasedSVGEngineEnabled())
        return createRenderer<RenderSVGRect>(*this, WTF::move(style));
    return createRenderer<LegacyRenderSVGRect>(*this, WTF::move(style));
}

}
