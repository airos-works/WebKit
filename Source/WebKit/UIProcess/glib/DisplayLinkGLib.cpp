/*
 * Copyright (C) 2023 Igalia S.L.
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
#include "DisplayLink.h"
#include "Logging.h"
#include <wtf/text/StringToIntegerConversion.h>

#if USE(SUMMIT)
#include "WebPageProxy.h"
#include "WebProcessPool.h"
#include "WebProcessProxy.h"
#include <wtf/MonotonicTime.h>
#include <wtf/RunLoop.h>
#endif

namespace WebKit {

using namespace WebCore;

void DisplayLink::platformInitialize()
{
    // FIXME: We can get here with displayID == 0 (webkit.org/b/212120), in which case DisplayVBlankMonitor defaults to the main screen.
    lazyInitialize(m_vblankMonitor, DisplayVBlankMonitor::create(m_displayID));
#if USE(SUMMIT)
    // The screen's refresh rate is read once, but the rate the vblank monitor
    // really ticks at changes under us: a foldable moves to its other screen
    // (Find N2: inner 120 Hz, outer 60 Hz for this app under ColorOS), or the
    // system lowers the app's rate. With a stale nominal rate of 120 and real
    // ticks at 60, every page that renders "near 60 fps" took every second
    // tick: rAF and WebGL ran at 30 fps where Chrome ran at 90. So the link
    // measures its ticks and, when they settle at another standard rate,
    // takes it as the nominal rate and tells the pages on this display.
    struct Cadence {
        MonotonicTime windowStart;
        MonotonicTime lastTick;
        unsigned ticks { 0 };
        FramesPerSecond candidate { 0 };
    };
    m_vblankMonitor->setHandler([this, cadence = Cadence { }]() mutable {
        auto now = MonotonicTime::now();
        // A gap (the monitor stopped, or a long stall) starts a new window.
        if (!cadence.ticks || now - cadence.lastTick > 50_ms) {
            cadence.windowStart = now;
            cadence.ticks = 0;
        }
        cadence.lastTick = now;
        if (++cadence.ticks > 1 && now - cadence.windowStart >= 500_ms && !getenv("WEBKIT_DISPLAY_REFRESH_THROTTLE_FPS")) {
            double measured = (cadence.ticks - 1) / (now - cadence.windowStart).seconds();
            cadence.ticks = 0;
            static constexpr FramesPerSecond standardRates[] = { 30, 48, 50, 60, 72, 90, 96, 120, 144, 165, 240 };
            FramesPerSecond snapped = 0;
            for (auto rate : standardRates) {
                if (std::abs(measured - rate) <= rate * 0.06)
                    snapped = rate;
            }
            // Two windows in a row agree: one window can be a few slow frames.
            if (snapped && snapped == cadence.candidate && snapped != m_displayNominalFramesPerSecond) {
                {
                    Locker locker { m_clientsLock };
                    RELEASE_LOG(DisplayLink, "[UI] DisplayLink for display %u ticks at %ufps, not %ufps", m_displayID, snapped, m_displayNominalFramesPerSecond);
                    m_displayNominalFramesPerSecond = snapped;
                    m_currentUpdate = { 0, snapped };
                }
                RunLoop::mainSingleton().dispatch([displayID = m_displayID] {
                    for (Ref pool : WebProcessPool::allProcessPools()) {
                        for (Ref process : pool->processes()) {
                            for (Ref page : process->mainPages()) {
                                if (page->displayID() == displayID)
                                    page->windowScreenDidChange(displayID);
                            }
                        }
                    }
                });
            }
            cadence.candidate = snapped;
        }
#else
    m_vblankMonitor->setHandler([this] {
#endif
        m_fpsThrottleCallCounter++;
        if (m_fpsThrottleCallCounter >= m_fpsThrottleRatio) {
            notifyObserversDisplayDidRefresh();
            m_fpsThrottleCallCounter = 0;
        }
    });

    unsigned refreshRate = m_vblankMonitor->refreshRate();
    m_displayNominalFramesPerSecond = refreshRate;
    if (const char* envString = getenv("WEBKIT_DISPLAY_REFRESH_THROTTLE_FPS")) {
        if (auto newValue = parseInteger<unsigned>(StringView::fromLatin1(envString))) {
            // The throttle FPS must be non zero and a factor of the real display refresh rate
            if (!*newValue)
                WTFLogAlways("WEBKIT_DISPLAY_REFRESH_THROTTLE_FPS=%s rejected: cannot be zero", envString); // NOLINT
            else if (refreshRate % *newValue)
                WTFLogAlways("WEBKIT_DISPLAY_REFRESH_THROTTLE_FPS=%s rejected: not a factor of refresh rate %ufps (remainder %u)", envString, refreshRate, refreshRate % *newValue); // NOLINT
            else
                m_displayNominalFramesPerSecond = *newValue;
        } else
            WTFLogAlways("WEBKIT_DISPLAY_REFRESH_THROTTLE_FPS=%s rejected: not a positive integer", envString); // NOLINT
    }

    m_fpsThrottleRatio = refreshRate / m_displayNominalFramesPerSecond;
    if (m_fpsThrottleRatio != 1)
        RELEASE_LOG(DisplayLink, "[UI] DisplayLink is throttled down from %ufps to %ufps", refreshRate, m_displayNominalFramesPerSecond);
}

void DisplayLink::platformFinalize()
{
    ASSERT(m_vblankMonitor);
    m_vblankMonitor->invalidate();
}

bool DisplayLink::platformIsRunning() const
{
    return m_vblankMonitor->isActive();
}

void DisplayLink::platformStart()
{
    m_vblankMonitor->start();
}

void DisplayLink::platformStop()
{
    m_vblankMonitor->stop();
}

} // namespace WebKit

