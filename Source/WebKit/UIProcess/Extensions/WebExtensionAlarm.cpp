/*
 * Copyright (C) 2023 Apple Inc. All rights reserved.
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
#include "WebExtensionAlarm.h"
#include <wtf/TZoneMallocInlines.h>

#if ENABLE(WK_WEB_EXTENSIONS)

#include "Logging.h"

namespace WebKit {

using namespace WebCore;

WTF_MAKE_TZONE_ALLOCATED_IMPL(WebExtensionAlarm);

#if USE(SUMMIT_EXTENSIONS)
// The timer runs in steps of at most a minute and the alarm fires once the
// wall clock has reached its time: an alarm due while the computer slept
// fires soon after it wakes, as in Chrome, and once, however many periods
// it missed.
static constexpr Seconds maximumTimerStep { 60_s };

void WebExtensionAlarm::schedule()
{
    scheduleAt(WallTime::now() + initialInterval());
}

void WebExtensionAlarm::scheduleAt(WallTime time)
{
    m_scheduledWallTime = time;
    m_parameters.nextScheduledTime = MonotonicTime::now() + std::max(0_s, time - WallTime::now());
    RELEASE_LOG_DEBUG(Extensions, "Scheduled alarm; in %" PUBLIC_LOG "f seconds; repeat = %" PUBLIC_LOG "f seconds", (time - WallTime::now()).seconds(), repeatInterval().seconds());
    if (!m_timer)
        m_timer = makeUnique<RunLoop::Timer>(RunLoop::currentSingleton(), "WebExtensionAlarm::Timer"_s, this, &WebExtensionAlarm::fire);
    armTimer();
}

void WebExtensionAlarm::armTimer()
{
    m_timer->startOneShot(std::clamp(m_scheduledWallTime - WallTime::now(), 0_s, maximumTimerStep));
}

void WebExtensionAlarm::fire()
{
    auto now = WallTime::now();
    if (now < m_scheduledWallTime) {
        armTimer();
        return;
    }
    // The handler can remove it (a one-time alarm is removed once it fired).
    Ref protectedThis { *this };
    bool repeats = !!repeatInterval();
    if (repeats) {
        // From now, not from the missed time, so a computer waking from sleep
        // gets one event, not one per missed period.
        m_scheduledWallTime = std::max(now, m_scheduledWallTime + repeatInterval());
        if (m_scheduledWallTime < now + repeatInterval() / 2)
            m_scheduledWallTime = now + repeatInterval();
    }
    m_handler(*this);
    if (!repeats) {
        m_timer = nullptr;
        return;
    }
    m_parameters.nextScheduledTime = MonotonicTime::now() + std::max(0_s, m_scheduledWallTime - WallTime::now());
    armTimer();
}
#else
void WebExtensionAlarm::schedule()
{
    m_parameters.nextScheduledTime = MonotonicTime::now() + initialInterval();

    RELEASE_LOG_DEBUG(Extensions, "Scheduled alarm; initial = %" PUBLIC_LOG "f seconds; repeat = %" PUBLIC_LOG "f seconds", initialInterval().seconds(), repeatInterval().seconds());

    m_timer = makeUnique<RunLoop::Timer>(RunLoop::currentSingleton(), "WebExtensionAlarm::Timer"_s, this, &WebExtensionAlarm::fire);
    m_timer->startOneShot(initialInterval());
}

void WebExtensionAlarm::fire()
{
    Ref protectedThis { *this };

    // Calculate the next scheduled time now, so the handler's work time does not count against it.
    auto nextScheduledTime = MonotonicTime::now() + repeatInterval();
    if (!m_hasFiredInitialTimer) {
        m_hasFiredInitialTimer = true;
        m_timer->startRepeating(repeatInterval());
    }

    m_handler(*this);

    if (!repeatInterval()) {
        m_timer = nullptr;
        return;
    }

    m_parameters.nextScheduledTime = nextScheduledTime;
}
#endif

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS)
