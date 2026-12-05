/*
 * Copyright (C) 2019-2020 Apple Inc. All rights reserved.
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
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "RenderingUpdateScheduler.h"

#include "Chrome.h"
#include "ChromeClient.h"
#include "DisplayRefreshMonitorManager.h"
#include "Logging.h"
#include "Page.h"
#include "Timer.h"
#include <wtf/SystemTracing.h>
#if USE(SUMMIT)
#include <wtf/text/MakeString.h>
#endif
#include <wtf/TZoneMallocInlines.h>
#include <wtf/text/TextStream.h>

#if USE(SUMMIT)
#include <cmath>
#include <cstdlib>
#include <cstring>
#endif

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(RenderingUpdateScheduler);

RenderingUpdateScheduler::RenderingUpdateScheduler(Page& page)
    : m_page(page)
{
    windowScreenDidChange(page.chrome().displayID());
}

RenderingUpdateScheduler::~RenderingUpdateScheduler() = default;

bool RenderingUpdateScheduler::scheduleAnimation()
{
    if (m_useTimer)
        return false;

    return DisplayRefreshMonitorManager::sharedManager().scheduleAnimation(*this);
}

void RenderingUpdateScheduler::adjustRenderingUpdateFrequency()
{
    auto renderingUpdateFramesPerSecond = protect(m_page)->preferredRenderingUpdateFramesPerSecond();
    if (renderingUpdateFramesPerSecond) {
        setPreferredFramesPerSecond(renderingUpdateFramesPerSecond.value());
        m_useTimer = false;
    } else
        m_useTimer = true;

    if (m_refreshTimer) {
        clearScheduled();
        scheduleRenderingUpdate();
    }
}

void RenderingUpdateScheduler::scheduleRenderingUpdate()
{
    LOG_WITH_STREAM(EventLoop, stream << "RenderingUpdateScheduler for page " << m_page.ptr() << " scheduleTimedRenderingUpdate() - already scheduled " << isScheduled() << " page visible " << m_page->isVisible());

    if (isScheduled())
        return;

    // Optimize the case when an invisible page wants just to schedule layer flush.
    if (!m_page->isVisible()) {
        triggerRenderingUpdate();
        return;
    }

    tracePoint(ScheduleRenderingUpdate);

    if (!scheduleAnimation()) {
        LOG_WITH_STREAM(DisplayLink, stream << "RenderingUpdateScheduler::scheduleRenderingUpdate for interval " << protect(m_page)->preferredRenderingUpdateInterval() << " falling back to timer");
        Seconds delay = protect(m_page)->preferredRenderingUpdateInterval();
#if USE(SUMMIT)
        // Haiku has no display link, so every update comes from this timer.
        // Counted from the request, the interval came on top of the time the
        // page took to ask (requestAnimationFrame from inside its callback):
        // a page asking 2 ms into its frame got a frame every 19 ms, 52 a
        // second (WebGL Aquarium). Count it from the last update's start, as a
        // display's refresh would; an update that is overdue runs at once.
        // SUMMIT_REFRESH_FROM_REQUEST=1 returns to the old timing.
        static const bool fromRequest = [] {
            const char* value = getenv("SUMMIT_REFRESH_FROM_REQUEST");
            return value && !strcmp(value, "1");
        }();
        // That interval is 15 ms, while the compositor composes on a grid of
        // its own, 60 frames a second: a page whose animation frames change
        // nothing (Lenis at rest, scripts that read scrollY) got 65 a second,
        // at no particular point of the compositor's frames. Once the
        // compositor has composed a frame, updates start just after its
        // frames are due instead, one a frame. An update that changes the
        // page waits for its composition as before (LayerTreeHost), so this
        // changes their timing only when the compositor is ahead.
        // SUMMIT_RENDERING_UPDATE_GRID=0 returns to the 15 ms timer.
        static const bool onFrameGrid = [] {
            const char* value = getenv("SUMMIT_RENDERING_UPDATE_GRID");
            return !value || strcmp(value, "0");
        }();
        auto grid = !fromRequest && onFrameGrid ? m_page->chrome().client().compositorFrameGridHaiku() : std::nullopt;
        // Throttled updates (half speed, say) keep their own interval.
        if (grid && delay <= grid->second * 1.5)
            delay = delayOnFrameGridHaiku(grid->first, grid->second);
        else if (!fromRequest && m_lastRefreshHaiku)
            delay = std::clamp(delay - (MonotonicTime::now() - m_lastRefreshHaiku), 0_s, delay);
#endif
        startTimer(delay);
    }
    
    protect(m_page)->didScheduleRenderingUpdate();
}

bool RenderingUpdateScheduler::isScheduled() const
{
    return m_refreshTimer || DisplayRefreshMonitorClient::isScheduled();
}
    
void RenderingUpdateScheduler::startTimer(Seconds delay)
{
    LOG_WITH_STREAM(EventLoop, stream << "RenderingUpdateScheduler for page " << m_page.ptr() << " startTimer(" << delay << ")");

    ASSERT(!m_refreshTimer);
    m_refreshTimer = makeUnique<Timer>(*this, &RenderingUpdateScheduler::displayRefreshFired);
    m_refreshTimer->startOneShot(delay);
}

void RenderingUpdateScheduler::clearScheduled()
{
    m_refreshTimer = nullptr;
}

#if USE(SUMMIT)
// The first start of a frame of the compositor's grid, a millisecond after
// one is due (its scene has been taken by then), that is at least half a
// period after the last update: one update a frame, and a timer that wakes a
// little early or late does not make two. An update that is overdue runs at
// once.
Seconds RenderingUpdateScheduler::delayOnFrameGridHaiku(MonotonicTime frameDue, Seconds period) const
{
    static constexpr Seconds afterDue = 1_ms;
    auto now = MonotonicTime::now();
    auto earliest = m_lastRefreshHaiku ? m_lastRefreshHaiku + period / 2 : now;
    auto frames = std::ceil((earliest - frameDue - afterDue) / period);
    return std::max(0_s, frameDue + afterDue + period * frames - now);
}

String RenderingUpdateScheduler::describeHaiku() const
{
    if (!isScheduled())
        return "idle"_s;
    if (!m_refreshTimer)
        return "pending through a display refresh monitor"_s;
    if (!m_refreshTimer->isActive())
        return "pending on a refresh timer that is not running"_s;
    return makeString("refresh timer due in "_s, m_refreshTimer->nextFireInterval().milliseconds(), " ms"_s);
}

void RenderingUpdateScheduler::restartHaiku()
{
    clearScheduled();
    triggerRenderingUpdate();
}
#endif

DisplayRefreshMonitorFactory* RenderingUpdateScheduler::displayRefreshMonitorFactory() const
{
    return m_page->chrome().client().displayRefreshMonitorFactory();
}

void RenderingUpdateScheduler::windowScreenDidChange(PlatformDisplayID displayID)
{
    adjustRenderingUpdateFrequency();
    DisplayRefreshMonitorManager::sharedManager().windowScreenDidChange(displayID, *this);
}

void RenderingUpdateScheduler::displayRefreshFired()
{
    LOG_WITH_STREAM(EventLoop, stream << "RenderingUpdateScheduler for page " << m_page.ptr() << " displayRefreshFired()");

    tracePoint(TriggerRenderingUpdate);

#if USE(SUMMIT)
    m_lastRefreshHaiku = MonotonicTime::now();
#endif
    clearScheduled();
    
    if (m_page->chrome().client().shouldTriggerRenderingUpdate(m_rescheduledRenderingUpdateCount)) {
        triggerRenderingUpdate();
        m_rescheduledRenderingUpdateCount = 0;
    } else {
        scheduleRenderingUpdate();
        ++m_rescheduledRenderingUpdateCount;
    }
}

void RenderingUpdateScheduler::triggerRenderingUpdate()
{
    m_page->chrome().client().triggerRenderingUpdate();
}

} // namespace WebCore
