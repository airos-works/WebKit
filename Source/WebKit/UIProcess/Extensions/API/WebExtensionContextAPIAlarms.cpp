/*
 * Copyright (C) 2023-2024 Apple Inc. All rights reserved.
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
#include "WebExtensionContext.h"

#if ENABLE(WK_WEB_EXTENSIONS)

#include "WebExtensionAlarm.h"
#include "WebExtensionConstants.h"
#include "WebExtensionContextProxyMessages.h"
#include "WebExtensionPermission.h"
#include "WebExtensionUtilities.h"
#include <wtf/text/MakeString.h>
#if USE(SUMMIT_EXTENSIONS)
#include "WebExtensionPackageFamily.h"
#include <wtf/HashSet.h>
#include <wtf/JSONValues.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#endif

namespace WebKit {

bool WebExtensionContext::isAlarmsMessageAllowed(IPC::Decoder& message)
{
    return isLoadedAndPrivilegedMessage(message) && hasPermission(WebExtensionPermission::alarms());
}

#if USE(SUMMIT_EXTENSIONS)
static HashSet<String>& unpackedExtensionsHaiku()
{
    static NeverDestroyed<HashSet<String>> identifiers;
    return identifiers;
}

void setWebExtensionUnpackedHaiku(const String& identifier, bool unpacked)
{
    ASSERT(RunLoop::isMain());
    if (unpacked)
        unpackedExtensionsHaiku().add(identifier);
    else
        unpackedExtensionsHaiku().remove(identifier);
}

bool webExtensionIsUnpackedHaiku(const String& identifier)
{
    return unpackedExtensionsHaiku().contains(identifier);
}
#endif

void WebExtensionContext::alarmsCreate(const String& name, Seconds initialInterval, Seconds repeatInterval, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "alarms.create()"_s;

    if (utf8Length(name) > webExtensionMaximumAlarmNameLength) {
        completionHandler(toWebExtensionError(apiName, nullString(), makeString("the alarm name exceeds the limit of "_s, webExtensionMaximumAlarmNameLength, " bytes"_s)));
        return;
    }

    // Replacing an existing alarm does not add to the count.
    if (!m_alarmMap.contains(name) && m_alarmMap.size() >= webExtensionMaximumNumberOfAlarms) {
        completionHandler(toWebExtensionError(apiName, nullString(), makeString("an extension cannot have more than "_s, webExtensionMaximumNumberOfAlarms, " active alarms"_s)));
        return;
    }

#if USE(SUMMIT_EXTENSIONS)
    // Chrome's minimum period, here where the browser knows the package:
    // not for Firefox packages (Firefox has none) nor for unpacked ones.
    if (!inTestingMode() && webExtensionPackageFamily(uniqueIdentifier()) != WebExtensionPackageFamily::Firefox && !webExtensionIsUnpackedHaiku(uniqueIdentifier())) {
        initialInterval = std::max(initialInterval, webExtensionMinimumAlarmInterval);
        repeatInterval = repeatInterval ? std::max(repeatInterval, webExtensionMinimumAlarmInterval) : 0_s;
    }
#endif
    m_alarmMap.set(name, WebExtensionAlarm::create(name, initialInterval, repeatInterval, [this, protectedThis = Ref { *this }](const WebExtensionAlarm& alarm) {
        fireAlarmsEventIfNeeded(alarm);

#if !USE(SUMMIT_EXTENSIONS)
        // Summit removes it in fireAlarmsEventIfNeeded(), for restored alarms too.
        if (!alarm.repeatInterval())
            m_alarmMap.remove(alarm.name());
#endif
    }));
#if USE(SUMMIT_EXTENSIONS)
    saveAlarmsHaiku();
#endif

    completionHandler({ });
}

#if USE(SUMMIT_EXTENSIONS)
static constexpr auto savedAlarmsKeyHaiku = "Alarms"_s;

// Chrome keeps an extension's alarms across browser restarts (until the
// extension is updated); Firefox does not.
static bool keepsAlarmsAcrossSessions(const WebExtensionContext& context)
{
    return context.storageIsPersistent() && webExtensionPackageFamily(context.uniqueIdentifier()) != WebExtensionPackageFamily::Firefox;
}

void WebExtensionContext::saveAlarmsHaiku()
{
    if (!m_state || !keepsAlarmsAcrossSessions(*this))
        return;
    Ref saved = JSON::Array::create();
    for (auto& alarm : m_alarmMap.values()) {
        Ref entry = JSON::Object::create();
        entry->setString("name"_s, alarm->name());
        entry->setDouble("scheduledTime"_s, alarm->scheduledWallTime().secondsSinceEpoch().milliseconds());
        entry->setDouble("periodInSeconds"_s, alarm->repeatInterval().seconds());
        saved->pushObject(WTF::move(entry));
    }
    if (!saved->length())
        m_state->remove(savedAlarmsKeyHaiku);
    else
        m_state->setArray(savedAlarmsKeyHaiku, WTF::move(saved));
    writeStateToStorage();
}

void WebExtensionContext::restoreAlarmsHaiku()
{
    if (!m_state)
        return;
    RefPtr saved = m_state->getArray(savedAlarmsKeyHaiku);
    if (!saved)
        return;
    // Updating the extension clears them, as in Chrome.
    if (!keepsAlarmsAcrossSessions(*this) || m_installReason != InstallReason::None) {
        m_state->remove(savedAlarmsKeyHaiku);
        return;
    }
    for (auto& value : *saved) {
        RefPtr entry = value->asObject();
        auto name = entry ? entry->getString("name"_s) : String();
        auto time = entry ? entry->getDouble("scheduledTime"_s) : std::nullopt;
        auto period = entry ? entry->getDouble("periodInSeconds"_s).value_or(0) : 0;
        if (name.isNull() || !time || !std::isfinite(*time) || !std::isfinite(period) || period < 0)
            continue;
        // Missed while the browser was not running: due now, as in Chrome.
        m_alarmMap.set(name, WebExtensionAlarm::create(name, WallTime::fromRawSeconds(*time / 1000), Seconds { period }, [this, protectedThis = Ref { *this }](const WebExtensionAlarm& alarm) {
            fireAlarmsEventIfNeeded(alarm);
        }));
    }
}
#endif

void WebExtensionContext::alarmsGet(const String& name, CompletionHandler<void(std::optional<WebExtensionAlarmParameters>&&)>&& completionHandler)
{
    if (RefPtr alarm = m_alarmMap.get(name))
        completionHandler(alarm->parameters());
    else
        completionHandler(std::nullopt);
}

void WebExtensionContext::alarmsClear(const String& name, CompletionHandler<void(bool)>&& completionHandler)
{
    bool success = m_alarmMap.remove(name);
#if USE(SUMMIT_EXTENSIONS)
    if (success)
        saveAlarmsHaiku();
#endif

    completionHandler(success);
}

void WebExtensionContext::alarmsGetAll(CompletionHandler<void(Vector<WebExtensionAlarmParameters>&&)>&& completionHandler)
{
    auto alarms = WTF::map(m_alarmMap.values(), [](auto&& alarm) {
        return alarm->parameters();
    });

    completionHandler(WTF::move(alarms));
}

void WebExtensionContext::alarmsClearAll(CompletionHandler<void()>&& completionHandler)
{
    m_alarmMap.clear();
#if USE(SUMMIT_EXTENSIONS)
    saveAlarmsHaiku();
#endif

    completionHandler();
}

void WebExtensionContext::fireAlarmsEventIfNeeded(const WebExtensionAlarm& alarm)
{
    constexpr auto type = WebExtensionEventListenerType::AlarmsOnAlarm;
#if USE(SUMMIT_EXTENSIONS)
    // The time it was due, read now: the alarm reschedules itself, and a
    // one-time alarm is gone once it fired, as in Chrome and Firefox.
    auto parameters = alarm.parameters();
    if (!alarm.repeatInterval()) {
        if (auto found = m_alarmMap.find(alarm.name()); found != m_alarmMap.end() && found->value.ptr() == &alarm) {
            m_alarmMap.remove(found);
            saveAlarmsHaiku();
        }
    }
    wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [=, this, protectedThis = Ref { *this }] {
        sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchAlarmsEvent(parameters));
    });
#else
    wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [=, this, protectedThis = Ref { *this }, parameters = alarm.parameters()] {
        sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchAlarmsEvent(parameters));
    });
#endif
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS)
