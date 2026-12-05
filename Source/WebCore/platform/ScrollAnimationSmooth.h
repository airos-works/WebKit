/*
 * Copyright (C) 2016 Igalia S.L.
 * Copyright (C) 2021 Apple Inc. All rights reserved.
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

#pragma once

#include "ScrollAnimation.h"
#include <wtf/TZoneMalloc.h>
#if PLATFORM(HAIKU)
#include <array>
#endif

namespace WebCore {

class FloatPoint;
class TimingFunction;

class ScrollAnimationSmooth final: public ScrollAnimation {
    WTF_MAKE_TZONE_ALLOCATED(ScrollAnimationSmooth);
    WTF_OVERRIDE_DELETE_FOR_CHECKED_PTR(ScrollAnimationSmooth);
public:
    ScrollAnimationSmooth(ScrollAnimationClient&);
    virtual ~ScrollAnimationSmooth();

    bool startAnimatedScrollToDestination(const FloatPoint& fromOffset, const FloatPoint& destinationOffset, ScrollAnimationCurve = ScrollAnimationCurve::Default);
    bool retargetActiveAnimation(const FloatPoint& newOffset) final;
    bool retargetActiveAnimation(const FloatPoint& newOffset, ScrollAnimationCurve);

    std::optional<FloatPoint> destinationOffset() const final { return m_destinationOffset; }
    ScrollAnimationCurve curve() const { return m_curve; }

    // Progress of the spring curve, from 0 to 1, at the given time since the start of the animation.
    static double springProgress(Seconds elapsedTime);

#if PLATFORM(HAIKU)
    // A wheel notch, or a step of a touchpad (Haiku's touchpads scroll with
    // wheel steps too): starts a wheel animation from fromOffset, or continues
    // the running one from where it is at the speed it has.
    static bool wheelPhysicsEnabledHaiku();
    bool startOrContinueWheelScrollHaiku(const FloatPoint& fromOffset, const FloatSize& delta, MonotonicTime eventTime);
#endif

private:

    void updateScrollExtents() final;
    void serviceAnimation(MonotonicTime) final;
    String debugDescription() const final;

    NODELETE Seconds durationFromDistance(const FloatSize&) const;

    bool animateScroll(MonotonicTime);

#if PLATFORM(HAIKU)
    // The first control point of an axis's cubic Bézier curve; the second is
    // fixed. (0, 0) starts at rest.
    struct WheelCurveHaiku {
        double x1 { 0 };
        double y1 { 0 };
    };
    FloatPoint wheelOffsetAtHaiku(MonotonicTime) const;
    FloatSize wheelVelocityAtHaiku(MonotonicTime) const;

    bool m_isWheelScrollHaiku { false };
    // The times of the last steps, newest first, and how many there are.
    std::array<MonotonicTime, 4> m_wheelEventTimesHaiku;
    unsigned m_wheelEventCountHaiku { 0 };
    WheelCurveHaiku m_wheelCurveXHaiku;
    WheelCurveHaiku m_wheelCurveYHaiku;
#endif

    Seconds m_duration;
    ScrollAnimationCurve m_curve { ScrollAnimationCurve::Default };

    FloatPoint m_startOffset;
    FloatPoint m_destinationOffset;

    RefPtr<TimingFunction> m_timingFunction;
};

} // namespace WebCore

SPECIALIZE_TYPE_TRAITS_SCROLL_ANIMATION(WebCore::ScrollAnimationSmooth, type() == WebCore::ScrollAnimation::Type::Smooth)
