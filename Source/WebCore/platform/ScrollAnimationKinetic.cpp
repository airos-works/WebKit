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

#include "config.h"
#include "ScrollAnimationKinetic.h"

#include "PlatformWheelEvent.h"
#include "ScrollExtents.h"
#include <wtf/TZoneMallocInlines.h>
#include <wtf/text/TextStream.h>
#if OS(ANDROID) && USE(SUMMIT)
#include <array>
#include <cmath>
#include <ranges>
#endif

/*
 * PerAxisData is a port of GtkKineticScrolling as of GTK+ 3.20,
 * mimicking its API and its behavior.
 *
 * All our curves are second degree linear differential equations, and
 * so they can always be written as linear combinations of 2 base
 * solutions. coef1 and coef2 are the coefficients to these two base
 * solutions, and are computed from the initial position and velocity.
 *
 * In the case of simple deceleration, the differential equation is
 *
 *   y'' = -my'
 *
 * With m the resistence factor. For this we use the following 2
 * base solutions:
 *
 *   f1(x) = 1
 *   f2(x) = exp(-mx)
 *
 * In the case of overshoot, the differential equation is
 *
 *   y'' = -my' - ky
 *
 * With m the resistance, and k the spring stiffness constant. We let
 * k = m^2 / 4, so that the system is critically damped (ie, returns to its
 * equilibrium position as quickly as possible, without oscillating), and offset
 * the whole thing, such that the equilibrium position is at 0. This gives the
 * base solutions
 *
 *   f1(x) = exp(-mx / 2)
 *   f2(x) = t exp(-mx / 2)
 */

static constexpr double decelFriction = 4;
static constexpr double velocityAccumulationFloor = 0.33;
static constexpr double velocityAccumulationCeil = 1.0;
static constexpr double velocityAccumulationMax = 6.0;
static constexpr Seconds scrollCaptureThreshold { 150_ms };

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(ScrollAnimationKinetic);

#if OS(ANDROID) && USE(SUMMIT)
// Android's fling physics (android.widget.OverScroller's SplineOverScroller),
// which Chrome and Firefox follow on Android: a flick of the same speed glides
// as far, for as long, along the same curve. In CSS pixels, taken as dp.
namespace AndroidFling {
static constexpr double inflexion = 0.35;
static constexpr double startTension = 0.5;
static constexpr double endTension = 1.0;
static constexpr double scrollFriction = 0.015; // ViewConfiguration.getScrollFriction()
static const double decelerationRate = std::log(0.78) / std::log(0.9);
static constexpr double gravityEarth = 9.80665;
static constexpr double inchesPerMeter = 39.37;
static constexpr double dpPerInch = 160;
static constexpr double physicalCoefficient = gravityEarth * inchesPerMeter * dpPerInch * 0.84;
static constexpr int samples = 100;

static const std::array<double, samples + 1>& splinePositions()
{
    static const auto positions = [] {
        std::array<double, samples + 1> positions;
        constexpr double p1 = startTension * inflexion;
        constexpr double p2 = 1.0 - endTension * (1.0 - inflexion);
        double xMin = 0;
        for (int i = 0; i < samples; ++i) {
            double alpha = static_cast<double>(i) / samples;
            double xMax = 1;
            double x, coefficient;
            while (true) {
                x = xMin + (xMax - xMin) / 2;
                coefficient = 3 * x * (1 - x);
                double tx = coefficient * ((1 - x) * p1 + x * p2) + x * x * x;
                if (std::abs(tx - alpha) < 1e-5)
                    break;
                if (tx > alpha)
                    xMax = x;
                else
                    xMin = x;
            }
            positions[i] = coefficient * ((1 - x) * startTension + x) + x * x * x;
        }
        positions[samples] = 1;
        return positions;
    }();
    return positions;
}

static double deceleration(double velocity)
{
    return std::log(inflexion * std::abs(velocity) / (scrollFriction * physicalCoefficient));
}

static double distance(double velocity)
{
    return scrollFriction * physicalCoefficient * std::exp(decelerationRate / (decelerationRate - 1) * deceleration(velocity));
}

static Seconds duration(double velocity)
{
    return Seconds(std::exp(deceleration(velocity) / (decelerationRate - 1)));
}
} // namespace AndroidFling
#endif

ScrollAnimationKinetic::PerAxisData::PerAxisData(double lower, double upper, double initialOffset, double initialVelocity)
    : m_lower(lower)
    , m_upper(upper)
    , m_coef1(initialVelocity / decelFriction + initialOffset)
    , m_coef2(-initialVelocity / decelFriction)
    , m_offset(clampTo(initialOffset, lower, upper))
    , m_velocity(initialOffset < lower || initialOffset > upper ? 0 : initialVelocity)
{
#if OS(ANDROID) && USE(SUMMIT)
    m_initialOffset = m_offset;
    if (m_velocity) {
        m_splineDistance = std::copysign(AndroidFling::distance(m_velocity), m_velocity);
        m_splineDuration = AndroidFling::duration(m_velocity);
    }
#endif
}

bool ScrollAnimationKinetic::PerAxisData::animateScroll(Seconds elapsedTime)
{
#if PLATFORM(HAIKU)
    // Haiku samples scroll animations at the time the next frame is due,
    // and a rendering update can sample that same time again: no time
    // passed, so nothing moved, which the test below took for a glide that
    // had come to rest. The kinetic scroll after a touchpad gesture ended
    // one frame after it began.
    if (m_elapsedTime > 0_s && elapsedTime <= m_elapsedTime)
        return m_velocity;
#endif
    auto lastOffset = m_offset;
    auto lastTime = m_elapsedTime;
    m_elapsedTime = elapsedTime;

#if OS(ANDROID) && USE(SUMMIT)
    if (!m_velocity || m_splineDuration <= 0_s)
        return false;
    double t = m_elapsedTime / m_splineDuration;
    double distanceCoefficient = 1;
    double velocityCoefficient = 0;
    if (int index = static_cast<int>(AndroidFling::samples * t); index < AndroidFling::samples) {
        auto& positions = AndroidFling::splinePositions();
        double tInf = static_cast<double>(index) / AndroidFling::samples;
        double tSup = static_cast<double>(index + 1) / AndroidFling::samples;
        velocityCoefficient = (positions[index + 1] - positions[index]) / (tSup - tInf);
        distanceCoefficient = positions[index] + (t - tInf) * velocityCoefficient;
    }
    m_offset = m_initialOffset + distanceCoefficient * m_splineDistance;
    m_velocity = velocityCoefficient * m_splineDistance / m_splineDuration.value();
    // A glide stops at the end of the page.
    if (m_offset <= m_lower || m_offset >= m_upper) {
        m_offset = clampTo(m_offset, m_lower, m_upper);
        m_velocity = 0;
    }
    if (t >= 1)
        m_velocity = 0;
    UNUSED_VARIABLE(lastOffset);
    UNUSED_VARIABLE(lastTime);
    return m_velocity;
#endif

    double exponentialPart = exp(-decelFriction * m_elapsedTime.value());
    m_offset = m_coef1 + m_coef2 * exponentialPart;
    m_velocity = -decelFriction * m_coef2 * exponentialPart;

    if (m_offset < m_lower) {
        m_velocity = m_lower - m_offset;
        m_offset = m_lower;
    } else if (m_offset > m_upper) {
        m_velocity = m_upper - m_offset;
        m_offset = m_upper;
    }

    if (std::abs(m_velocity) < 1 || (lastTime > 0_s && std::abs(m_offset - lastOffset) < 1)) {
        m_offset = round(m_offset);
        m_velocity = 0;
    }

    return m_velocity;
}

ScrollAnimationKinetic::ScrollAnimationKinetic(ScrollAnimationClient& client)
    : ScrollAnimation(Type::Kinetic, client)
{
}

ScrollAnimationKinetic::~ScrollAnimationKinetic() = default;

void ScrollAnimationKinetic::appendToScrollHistory(const PlatformWheelEvent& event)
{
    m_scrollHistory.removeAllMatching([&event] (PlatformWheelEvent& otherEvent) -> bool {
        return (event.timestamp() - otherEvent.timestamp()) > scrollCaptureThreshold;
    });

    m_scrollHistory.append(event);
}

void ScrollAnimationKinetic::clearScrollHistory()
{
    m_scrollHistory.clear();
}

FloatSize ScrollAnimationKinetic::computeVelocity()
{
    if (m_scrollHistory.isEmpty())
        return { };

    auto first = m_scrollHistory[0].timestamp();
    auto last = m_scrollHistory.rbegin()->timestamp();

    if (last == first)
        return { };

    FloatPoint accumDelta;
    for (const auto& scrollEvent : m_scrollHistory)
        accumDelta += FloatPoint(scrollEvent.deltaX(), scrollEvent.deltaY());

    // FIXME: It's odd that computeVelocity() has the side effect of clearing history.
#if OS(ANDROID) && USE(SUMMIT)
    // As Android's VelocityTracker: the finger's speed over its last 100 ms
    // of movement, not counting the lift (which does not move it); a finger
    // that rested 40 ms before lifting does not fling.
    {
        auto history = std::exchange(m_scrollHistory, { });
        std::optional<MonotonicTime> lastMove;
        for (auto& event : history | std::views::reverse) {
            if (event.deltaX() || event.deltaY()) {
                lastMove = event.timestamp();
                break;
            }
        }
        if (!lastMove || last - *lastMove > 40_ms)
            return { };
        FloatPoint moved;
        std::optional<MonotonicTime> firstInWindow;
        for (auto& event : history) {
            if (event.timestamp() > *lastMove || *lastMove - event.timestamp() > 100_ms)
                continue;
            if (!firstInWindow) {
                // The first event's movement happened before its time.
                firstInWindow = event.timestamp();
                continue;
            }
            moved += FloatPoint(event.deltaX(), event.deltaY());
        }
        if (!firstInWindow || *lastMove <= *firstInWindow)
            return { };
        auto span = (*lastMove - *firstInWindow).value();
        return FloatSize(moved.x() * -1 / span, moved.y() * -1 / span);
    }
#elif PLATFORM(HAIKU)
    // The movement of the last 150 ms over the time it took. A gesture that
    // began before then moved all that time, also where no event came: a
    // slow touchpad scroll sends one every few hundred milliseconds, and its
    // last step and the gesture's end, 30 ms apart, made a speed ten times
    // the finger's (a 10 pixel step glided on 70 pixels). A gesture that
    // began within it (a flick) is measured from its start.
    const bool beganInHistory = m_scrollHistory[0].phase() == PlatformWheelEventPhase::Began;
    const Seconds span = beganInHistory ? last - first : std::max(last - first, scrollCaptureThreshold);
    m_scrollHistory.clear();

    return FloatSize(accumDelta.x() * -1 / span.value(), accumDelta.y() * -1 / span.value());
#else
    m_scrollHistory.clear();

    return FloatSize(accumDelta.x() * -1 / (last - first).value(), accumDelta.y() * -1 / (last - first).value());
#endif
}

bool ScrollAnimationKinetic::startAnimatedScrollWithInitialVelocity(const FloatPoint& initialOffset, const FloatSize& velocity, const FloatSize& previousVelocity, bool mayHScroll, bool mayVScroll)
{
    m_initialOffset = initialOffset;
    m_initialVelocity = velocity;

    stop();

    if (velocity.isZero()) {
        m_horizontalData = std::nullopt;
        m_verticalData = std::nullopt;
        return false;
    }

    auto extents = m_client.scrollExtentsForAnimation(*this);

    auto accumulateVelocity = [&](double velocity, double previousVelocity) -> double {
        if ((std::signbit(previousVelocity) == std::signbit(velocity))
            && (std::abs(velocity) >= std::abs(previousVelocity * velocityAccumulationFloor))) {
            double minVelocity = previousVelocity * velocityAccumulationFloor;
            double maxVelocity = previousVelocity * velocityAccumulationCeil;
            double accumulationMultiplier = (velocity - minVelocity) / (maxVelocity - minVelocity);
            velocity += previousVelocity * std::min(accumulationMultiplier, velocityAccumulationMax);
        }

        return velocity;
    };

    if (mayHScroll) {
        m_horizontalData = PerAxisData(extents.minimumScrollOffset().x(),
            extents.maximumScrollOffset().x(),
            initialOffset.x(), accumulateVelocity(velocity.width(), previousVelocity.width()));
    } else
        m_horizontalData = std::nullopt;

    if (mayVScroll) {
        m_verticalData = PerAxisData(extents.minimumScrollOffset().y(),
            extents.maximumScrollOffset().y(),
            initialOffset.y(), accumulateVelocity(velocity.height(), previousVelocity.height()));
    } else
        m_verticalData = std::nullopt;

    m_currentOffset = initialOffset;
    didStart(MonotonicTime::now());
    return true;
}

bool ScrollAnimationKinetic::retargetActiveAnimation(const FloatPoint&)
{
    if (!isActive())
        return false;
    
    // FIXME: Implement retargeting.
    return false;
}

void ScrollAnimationKinetic::serviceAnimation(MonotonicTime currentTime)
{
    auto elapsedTime = timeSinceStart(currentTime);

    if (m_horizontalData && !m_horizontalData.value().animateScroll(elapsedTime))
        m_horizontalData = std::nullopt;

    if (m_verticalData && !m_verticalData.value().animateScroll(elapsedTime))
        m_verticalData = std::nullopt;

    double x = m_horizontalData ? m_horizontalData.value().offset() : m_currentOffset.x();
    double y = m_verticalData ? m_verticalData.value().offset() : m_currentOffset.y();
    m_currentOffset = FloatPoint(x, y);
    m_client.scrollAnimationDidUpdate(*this, m_currentOffset);

    if (!m_horizontalData && !m_verticalData)
        didEnd();
}

String ScrollAnimationKinetic::debugDescription() const
{
    TextStream textStream;
    textStream << "ScrollAnimationKinetic " << this << " active " << isActive() << " current offset " << currentOffset();
    return textStream.release();
}

FloatSize ScrollAnimationKinetic::accumulateVelocityFromPreviousGesture(const MonotonicTime lastStartTime, const FloatPoint& lastInitialOffset, const FloatSize& lastInitialVelocity)
{
    auto elapsedTime = MonotonicTime::now() - lastStartTime;
    auto extents = m_client.scrollExtentsForAnimation(*this);

    auto horizontalData = PerAxisData(extents.minimumScrollOffset().x(),
        extents.maximumScrollOffset().x(),
        lastInitialOffset.x(), lastInitialVelocity.width());

    auto verticalData = PerAxisData(extents.minimumScrollOffset().y(),
        extents.maximumScrollOffset().y(),
        lastInitialOffset.y(), lastInitialVelocity.height());

    horizontalData.animateScroll(elapsedTime);
    verticalData.animateScroll(elapsedTime);

    return FloatSize(horizontalData.velocity(), verticalData.velocity());
}

} // namespace WebCore
