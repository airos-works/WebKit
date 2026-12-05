/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

// chrome.idle in the UI process. The state comes from Haiku's input server
// and screen saver here, or from what the embedder reports on WPE
// (SummitExtensionsWPE.cpp). Watching it here, not in the extension's own
// pages, lets onStateChanged wake a background that was unloaded, as in
// Chrome and Firefox.

#include "config.h"
#include "WebExtensionContext.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "MessageSenderInlines.h"
#include "WebExtensionContextProxyMessages.h"
#include "WebExtensionEventListenerType.h"
#include "WebProcessProxy.h"
#include <wtf/RunLoop.h>

#if PLATFORM(HAIKU)
#include <File.h>
#include <FindDirectory.h>
#include <InterfaceDefs.h>
#include <Message.h>
#include <OS.h>
#include <Path.h>
#include <Roster.h>
#endif

namespace WebKit {

// As often as the web process polled before; idle_time() is a cheap call.
static constexpr Seconds idleMonitorInterval { 5_s };

#if PLATFORM(HAIKU)
// The screen saver asks for the password when it ends (it is "locked") once
// it has run longer than the lock delay, or at once when started by the
// "lock now" corner or key (screen_blanker's ScreenBlanker.cpp). It is
// started by inactivity after the blank time.
static bool screenIsLockedHaiku(bigtime_t idleTime)
{
    if (!be_roster || !be_roster->IsRunning("application/x-vnd.Haiku.screenblanker"))
        return false;
    BPath path;
    if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK || path.Append("ScreenSaver_settings") != B_OK)
        return false;
    BFile file(path.Path(), B_READ_ONLY);
    BMessage settings;
    if (file.InitCheck() != B_OK || settings.Unflatten(&file) != B_OK)
        return false;
    bool lockEnabled = false;
    if (settings.FindBool("lockenable", &lockEnabled) != B_OK || !lockEnabled)
        return false;
    int32 lockDelay = 0;
    int32 blankTime = 0;
    settings.FindInt32("lockdelay", &lockDelay);
    settings.FindInt32("timefade", &blankTime);
    // Running although the person was idle for less than the blank time: it
    // was started on purpose, which locks at once.
    if (idleTime < static_cast<bigtime_t>(blankTime) * 1000000)
        return true;
    return idleTime >= static_cast<bigtime_t>(lockDelay) * 1000000;
}

void WebExtensionContext::idleQueryStateHaiku(double detectionIntervalInSeconds, CompletionHandler<void(String&&)>&& completion)
{
    auto idleTime = idle_time();
    if (screenIsLockedHaiku(idleTime)) {
        completion("locked"_s);
        return;
    }
    completion(Seconds::fromMicroseconds(idleTime) >= Seconds { detectionIntervalInSeconds } ? "idle"_s : "active"_s);
}
#endif

void WebExtensionContext::idleMonitorHaiku(double detectionIntervalInSeconds)
{
    // 0: only start watching (onStateChanged was used).
    if (std::isfinite(detectionIntervalInSeconds) && detectionIntervalInSeconds >= 15)
        m_idleDetectionIntervalHaiku = Seconds { detectionIntervalInSeconds };
    if (!m_idleMonitorTimerHaiku) {
        m_idleMonitorTimerHaiku = makeUnique<RunLoop::Timer>(RunLoop::mainSingleton(), "WebExtensionContext::IdleMonitor"_s, this, &WebExtensionContext::checkIdleStateHaiku);
        m_idleMonitorTimerHaiku->startRepeating(idleMonitorInterval);
        idleQueryStateHaiku(m_idleDetectionIntervalHaiku.seconds(), [this, protectedThis = Ref { *this }](String&& state) {
            m_idleStateHaiku = WTF::move(state);
        });
    }
}

void WebExtensionContext::startIdleMonitorIfNeededHaiku()
{
    // A background that listened before it was unloaded, at launch.
    if (m_backgroundContentEventListeners.contains(WebExtensionEventListenerType::IdleOnStateChanged))
        idleMonitorHaiku(0);
}

void WebExtensionContext::checkIdleStateHaiku()
{
    if (!isLoaded() || !hasPermission("idle"_s)) {
        m_idleMonitorTimerHaiku = nullptr;
        return;
    }
    idleQueryStateHaiku(m_idleDetectionIntervalHaiku.seconds(), [this, protectedThis = Ref { *this }](String&& state) {
        if (state == m_idleStateHaiku)
            return;
        m_idleStateHaiku = state;
        constexpr auto type = WebExtensionEventListenerType::IdleOnStateChanged;
        wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [this, protectedThis = Ref { *this }, state = WTF::move(state)] {
            sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchIdleStateChangedHaiku(state));
        });
    });
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
