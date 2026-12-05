/*
 * Copyright (C) 2016 Igalia S.L.
 * Copyright (C) 2015-2021 Apple Inc. All rights reserved.
 * Copyright (c) 2011 Google Inc. All rights reserved.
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
#include "ScrollAnimationSmooth.h"

#include "FloatPoint.h"
#include "GeometryUtilities.h"
#include "KeyboardScroll.h"
#include "ScrollExtents.h"
#include "ScrollableArea.h"
#include "SpringSolver.h"
#include "TimingFunction.h"
#include "UnitBezier.h"
#include <wtf/TZoneMallocInlines.h>
#include <wtf/text/TextStream.h>

#if PLATFORM(HAIKU)
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#endif

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(ScrollAnimationSmooth);

static const float animationSpeed { 1000.0f };
static const Seconds maxAnimationDuration { 200_ms };

// The end of the spring is imperceptible, so finish once the remaining distance is a fraction of a pixel.
static constexpr float springAnimationCompletionDistance { 0.25 };

#if PLATFORM(HAIKU)
// Wheel scrolling. A notch scrolled 100 px in 100 ms (the distance at
// 1000 px/s), and a notch that came while it ran restarted the animation from
// where it was, at the speed an ease-out starts with. Between slow notches,
// and between the steps of a touchpad (Haiku's touchpads scroll with wheel
// steps, 30 to 200 ms apart), the page stopped and then lurched. As in
// Firefox, a step now continues the motion: the new curve starts at the
// position and speed the running one has at that moment, ends where all the
// steps add up to, and lasts twice the recent gap between steps (80 to
// 250 ms), so that it is still running when the next step comes. A first step
// takes longest. Unlike Firefox, which counts imaginary long gaps before it,
// the second step's gap is the average already: those gaps made the first
// steps of a quick burst too slow, and the page then caught up at one and a
// half times the speed it settled at.
// SUMMIT_SMOOTH_WHEEL=0 animates as before; SUMMIT_SMOOTH_WHEEL_MS=MIN,MAX
// sets the shortest and longest animation in milliseconds.
struct WheelPhysicsHaiku {
    bool enabled { true };
    Seconds minimumDuration { 80_ms };
    Seconds maximumDuration { 250_ms };
};

static const WheelPhysicsHaiku& wheelPhysicsHaiku()
{
    static const WheelPhysicsHaiku physics = [] {
        WheelPhysicsHaiku physics;
        if (const char* value = std::getenv("SUMMIT_SMOOTH_WHEEL"); value && !std::strcmp(value, "0"))
            physics.enabled = false;
        if (const char* value = std::getenv("SUMMIT_SMOOTH_WHEEL_MS")) {
            unsigned minimum = 0;
            unsigned maximum = 0;
            if (std::sscanf(value, "%u,%u", &minimum, &maximum) == 2 && minimum >= 16 && minimum <= maximum && maximum <= 1000) {
                physics.minimumDuration = Seconds::fromMilliseconds(minimum);
                physics.maximumDuration = Seconds::fromMilliseconds(maximum);
            }
        }
        return physics;
    }();
    return physics;
}

// The original defaults of Firefox's Bézier scroll physics
// (general.smoothScroll.durationToIntervalRatio, currentVelocityWeighting,
// stopDecelerationWeighting).
static constexpr double wheelDurationToGapRatioHaiku = 2;
static constexpr double wheelVelocityWeightingHaiku = 0.25;
static constexpr double wheelStopDecelerationWeightingHaiku = 0.4;

// A cubic Bézier curve from (0, 0) to (1, 1) through (x1, y1) and
// (1 - stopDecelerationWeighting, 1), as functions of its parameter s.
struct WheelBezierHaiku {
    WheelBezierHaiku(double x1, double y1)
    {
        constexpr double x2 = 1 - wheelStopDecelerationWeightingHaiku;
        constexpr double y2 = 1;
        cx = 3 * x1;
        bx = 3 * (x2 - x1) - cx;
        ax = 1 - cx - bx;
        cy = 3 * y1;
        by = 3 * (y2 - y1) - cy;
        ay = 1 - cy - by;
    }
    double x(double s) const { return ((ax * s + bx) * s + cx) * s; }
    double y(double s) const { return ((ay * s + by) * s + cy) * s; }
    double dx(double s) const { return (3 * ax * s + 2 * bx) * s + cx; }
    double dy(double s) const { return (3 * ay * s + 2 * by) * s + cy; }
    // The parameter at which the curve reaches time fraction t (x is monotonic).
    double solve(double t) const
    {
        if (t <= 0)
            return 0;
        if (t >= 1)
            return 1;
        double s = t;
        for (int i = 0; i < 8; ++i) {
            double error = x(s) - t;
            if (std::abs(error) < 1e-7)
                return s;
            double slope = dx(s);
            if (slope < 1e-6)
                break;
            s -= error / slope;
            if (s < 0 || s > 1)
                break;
        }
        double low = 0;
        double high = 1;
        s = t;
        while (high - low > 1e-9) {
            s = (low + high) / 2;
            if (x(s) < t)
                low = s;
            else
                high = s;
        }
        return s;
    }

    double ax, bx, cx, ay, by, cy;
};

bool ScrollAnimationSmooth::wheelPhysicsEnabledHaiku()
{
    return wheelPhysicsHaiku().enabled;
}

FloatPoint ScrollAnimationSmooth::wheelOffsetAtHaiku(MonotonicTime time) const
{
    double fraction = m_duration ? std::clamp((time - m_startTime) / m_duration, 0.0, 1.0) : 1.0;
    auto progress = [fraction](const WheelCurveHaiku& curve) {
        WheelBezierHaiku bezier(curve.x1, curve.y1);
        return static_cast<float>(bezier.y(bezier.solve(fraction)));
    };
    return {
        std::lerp(m_startOffset.x(), m_destinationOffset.x(), progress(m_wheelCurveXHaiku)),
        std::lerp(m_startOffset.y(), m_destinationOffset.y(), progress(m_wheelCurveYHaiku)),
    };
}

FloatSize ScrollAnimationSmooth::wheelVelocityAtHaiku(MonotonicTime time) const
{
    if (!m_duration)
        return { };
    double fraction = std::max(0.0, (time - m_startTime) / m_duration);
    if (fraction >= 1)
        return { };
    auto velocity = [&](const WheelCurveHaiku& curve, float from, float to) {
        WheelBezierHaiku bezier(curve.x1, curve.y1);
        // At s = 0 a curve that starts at rest has dx = dy = 0; its direction
        // is that just after.
        double s = std::max(bezier.solve(fraction), 1e-3);
        double dx = bezier.dx(s);
        if (dx <= 0)
            return 0.0f;
        return static_cast<float>((to - from) * bezier.dy(s) / dx / m_duration.seconds());
    };
    return {
        velocity(m_wheelCurveXHaiku, m_startOffset.x(), m_destinationOffset.x()),
        velocity(m_wheelCurveYHaiku, m_startOffset.y(), m_destinationOffset.y()),
    };
}

bool ScrollAnimationSmooth::startOrContinueWheelScrollHaiku(const FloatPoint& fromOffset, const FloatSize& delta, MonotonicTime eventTime)
{
    const auto& physics = wheelPhysicsHaiku();
    auto now = MonotonicTime::now();
    // The gaps between steps come from the input device's clock ("when"), so
    // that a step held up on the way here does not shorten the next one.
    if (!eventTime || eventTime > now || eventTime < now - 1_s)
        eventTime = now;

    FloatPoint offset = fromOffset;
    FloatSize velocity;
    FloatPoint destination = fromOffset + delta;
    bool wheelScrollActive = isActive() && m_isWheelScrollHaiku;
    bool continues = wheelScrollActive && now < m_startTime + m_duration;
    if (continues) {
        offset = wheelOffsetAtHaiku(now);
        velocity = wheelVelocityAtHaiku(now);
        destination = m_destinationOffset + delta;
        // Up to the last three gaps, so that one late step changes little.
        m_wheelEventTimesHaiku = { eventTime, m_wheelEventTimesHaiku[0], m_wheelEventTimesHaiku[1], m_wheelEventTimesHaiku[2] };
        m_wheelEventCountHaiku = std::min<unsigned>(m_wheelEventCountHaiku + 1, m_wheelEventTimesHaiku.size());
        Seconds averageGap = (eventTime - m_wheelEventTimesHaiku[m_wheelEventCountHaiku - 1]) / (m_wheelEventCountHaiku - 1);
        m_duration = std::clamp(averageGap * wheelDurationToGapRatioHaiku, physics.minimumDuration, physics.maximumDuration);
    } else {
        // An animation that is over but has not had its last refresh yet
        // still has the rest of its distance to go.
        if (wheelScrollActive)
            destination = m_destinationOffset + delta;
        m_wheelEventTimesHaiku = { eventTime, { }, { }, { } };
        m_wheelEventCountHaiku = 1;
        m_duration = physics.maximumDuration;
    }

    auto extents = m_client.scrollExtentsForAnimation(*this);
    destination = destination.constrainedBetween(extents.minimumScrollOffset(), extents.maximumScrollOffset());
    if (!continues && destination == offset)
        return false;

    // The curve's first control point gives its start the current speed:
    // its slope there is the speed as a share of the average speed.
    auto curveFor = [this](float from, float to, float speed) -> WheelCurveHaiku {
        if (from == to || !speed)
            return { };
        double slope = speed * m_duration.seconds() / (to - from);
        double normalization = std::hypot(1.0, slope);
        return { wheelVelocityWeightingHaiku / normalization, wheelVelocityWeightingHaiku * slope / normalization };
    };
    m_wheelCurveXHaiku = curveFor(offset.x(), destination.x(), velocity.width());
    m_wheelCurveYHaiku = curveFor(offset.y(), destination.y(), velocity.height());
    m_startOffset = offset;
    m_destinationOffset = destination;
    if (!continues)
        m_currentOffset = offset;
    m_isWheelScrollHaiku = true;
    m_curve = ScrollAnimationCurve::Default;

    if (isActive())
        m_startTime = now;
    else
        didStart(now);
    return true;
}
#endif

ScrollAnimationSmooth::ScrollAnimationSmooth(ScrollAnimationClient& client)
    : ScrollAnimation(Type::Smooth, client)
    , m_timingFunction(CubicBezierTimingFunction::create())
{
}

ScrollAnimationSmooth::~ScrollAnimationSmooth() = default;

bool ScrollAnimationSmooth::startAnimatedScrollToDestination(const FloatPoint& fromOffset, const FloatPoint& destinationOffset, ScrollAnimationCurve curve)
{
    auto extents = m_client.scrollExtentsForAnimation(*this);

    m_curve = curve;
    m_currentOffset = m_startOffset = fromOffset;
    m_destinationOffset = destinationOffset.constrainedBetween(extents.minimumScrollOffset(), extents.maximumScrollOffset());

    if (!isActive() && fromOffset == m_destinationOffset)
        return false;

    m_duration = durationFromDistance(m_destinationOffset - m_startOffset);
    if (!m_duration)
        return false;

    downcast<CubicBezierTimingFunction>(*m_timingFunction).setTimingFunctionPreset(CubicBezierTimingFunction::TimingFunctionPreset::EaseInOut);

    if (!isActive())
        didStart(MonotonicTime::now());

    return true;
}

bool ScrollAnimationSmooth::retargetActiveAnimation(const FloatPoint& newOffset)
{
    return retargetActiveAnimation(newOffset, m_curve);
}

bool ScrollAnimationSmooth::retargetActiveAnimation(const FloatPoint& newOffset, ScrollAnimationCurve curve)
{
    if (!isActive())
        return false;

    auto extents = m_client.scrollExtentsForAnimation(*this);

#if PLATFORM(HAIKU)
    m_isWheelScrollHaiku = false;
#endif
    m_curve = curve;
    m_startTime = MonotonicTime::now();
    m_startOffset = m_currentOffset;
    m_destinationOffset = newOffset.constrainedBetween(extents.minimumScrollOffset(), extents.maximumScrollOffset());
    m_duration = durationFromDistance(m_destinationOffset - m_startOffset);
    downcast<CubicBezierTimingFunction>(*m_timingFunction).setTimingFunctionPreset(CubicBezierTimingFunction::TimingFunctionPreset::EaseOut);
    m_timingFunction = CubicBezierTimingFunction::create(CubicBezierTimingFunction::TimingFunctionPreset::EaseOut);

    if (m_currentOffset == m_destinationOffset || !m_duration)
        return false;

    return true;
}

void ScrollAnimationSmooth::updateScrollExtents()
{
    auto extents = m_client.scrollExtentsForAnimation(*this);
    // FIXME: Ideally fix up m_startOffset so m_currentOffset doesn't go backwards.
    m_destinationOffset = m_destinationOffset.constrainedBetween(extents.minimumScrollOffset(), extents.maximumScrollOffset());
}

Seconds ScrollAnimationSmooth::durationFromDistance(const FloatSize& delta) const
{
    float distance = euclidianDistance(delta);
    if (m_curve == ScrollAnimationCurve::Spring)
        return distance ? DocumentEdgeScrollSpring::duration : 0_s;
    return std::min(Seconds(distance / animationSpeed), maxAnimationDuration);
}

double ScrollAnimationSmooth::springProgress(Seconds elapsedTime)
{
    // Computed the same way SpringSolver computes the damping ratio, so that the ratio is exactly 1.
    double damping = 2 * std::sqrt(DocumentEdgeScrollSpring::stiffness * DocumentEdgeScrollSpring::mass);

    // Like a CAMediaTimingFunction, the bezier warps time before the spring is evaluated. It removes the
    // initial ease-in of the spring, so that the curve resembles exponential decay.
    auto& controlPoints = DocumentEdgeScrollSpring::timingFunctionControlPoints;
    double fractionComplete = std::clamp(elapsedTime / DocumentEdgeScrollSpring::duration, 0.0, 1.0);
    double warpedTime = UnitBezier(controlPoints[0], controlPoints[1], controlPoints[2], controlPoints[3]).solve(fractionComplete, UnitBezier::kBezierEpsilon) * DocumentEdgeScrollSpring::duration.value();

    return SpringSolver(DocumentEdgeScrollSpring::mass, DocumentEdgeScrollSpring::stiffness, damping, 0).solve(warpedTime);
}

void ScrollAnimationSmooth::serviceAnimation(MonotonicTime currentTime)
{
    bool animationActive = animateScroll(currentTime);
    m_client.scrollAnimationDidUpdate(*this, m_currentOffset);
    if (!animationActive)
        didEnd();
}

bool ScrollAnimationSmooth::animateScroll(MonotonicTime currentTime)
{
#if PLATFORM(HAIKU)
    if (m_isWheelScrollHaiku) {
        m_currentOffset = wheelOffsetAtHaiku(currentTime);
        return currentTime < m_startTime + m_duration;
    }
#endif
    MonotonicTime endTime = m_startTime + m_duration;
    currentTime = std::min(currentTime, endTime);

    float progress;
    if (m_curve == ScrollAnimationCurve::Spring)
        progress = springProgress(currentTime - m_startTime);
    else {
        double fractionComplete = (currentTime - m_startTime) / m_duration;
        progress = protect(m_timingFunction)->transformProgress(fractionComplete, m_duration.value());
    }

    m_currentOffset = {
        std::lerp(m_startOffset.x(), m_destinationOffset.x(), progress),
        std::lerp(m_startOffset.y(), m_destinationOffset.y(), progress),
    };

    if (m_curve == ScrollAnimationCurve::Spring && (currentTime == endTime || euclidianDistance(m_destinationOffset - m_currentOffset) < springAnimationCompletionDistance)) {
        m_currentOffset = m_destinationOffset;
        return false;
    }

    return currentTime < endTime;
}

String ScrollAnimationSmooth::debugDescription() const
{
    TextStream textStream;
    textStream << "ScrollAnimationSmooth " << this << " active " << isActive() << " curve " << m_curve << " from " << m_startOffset << " to " << m_destinationOffset << " current offset " << currentOffset();
    return textStream.release();
}

} // namespace WebCore
