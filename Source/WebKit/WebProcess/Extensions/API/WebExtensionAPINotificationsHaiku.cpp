/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPINotificationsHaiku.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "JSWebExtensionWrapper.h"
#include "MessageSenderInlines.h"
#include "Protected.h"
#include "WebExtensionAPINamespace.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionPermission.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#include <wtf/JSONValues.h>
#include <wtf/text/MakeString.h>

namespace WebKit {
// Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/notifications
// The notifications are the UI process's (WebExtensionContextUIHaiku.cpp):
// one list for all of the extension's processes, kept for a service worker
// that starts again, and shown there (the native notification server on
// Haiku, the app on Android). Its events come back as
// DispatchNotificationsEventHaiku (clicks) and DispatchHistoryEventHaiku
// (shown, closed with byUser).

void WebExtensionAPINotificationsHaiku::send(const String& method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&& callback,
    Function<void(WebExtensionCallbackHandler&, const String& resultJSON)>&& answer)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::SidebarActionHaiku(makeString("summit.notifications."_s, method), arguments->toJSONString()),
        [protectedThis = Ref { *this }, callback = WTF::move(callback), answer = WTF::move(answer)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            answer(callback, *result);
        }, extensionContext().identifier());
}

static void answerJSONHaiku(WebExtensionCallbackHandler& callback, const String& json)
{
    auto context = callback.globalContext();
    Protected<JSValueRef> value(context, JSValueMakeFromJSONString(context, toJSString(json).get()));
    callback.call(value.get());
}

void WebExtensionAPINotificationsHaiku::createNotification(const String& identifier, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    RefPtr object = options ? options->asObject() : nullptr;
    if (!object) {
        outExceptionString = toErrorString(nullString(), "options"_s, "an object is expected"_s);
        return;
    }
    if (object->getString("title"_s).isNull() || object->getString("message"_s).isNull()) {
        outExceptionString = toErrorString(nullString(), "options"_s, "title and message strings are required"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    arguments->setString("id"_s, identifier);
    arguments->setObject("options"_s, object.releaseNonNull());
    send("create"_s, WTF::move(arguments), WTF::move(callback), answerJSONHaiku);
}

void WebExtensionAPINotificationsHaiku::update(const String& identifier, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    RefPtr object = options ? options->asObject() : nullptr;
    if (!object) {
        outExceptionString = toErrorString(nullString(), "options"_s, "an object is expected"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    arguments->setString("id"_s, identifier);
    arguments->setObject("options"_s, object.releaseNonNull());
    send("update"_s, WTF::move(arguments), WTF::move(callback), answerJSONHaiku);
}

void WebExtensionAPINotificationsHaiku::clear(const String& identifier, Ref<WebExtensionCallbackHandler>&& callback)
{
    Ref arguments = JSON::Object::create();
    arguments->setString("id"_s, identifier);
    send("clear"_s, WTF::move(arguments), WTF::move(callback), answerJSONHaiku);
}

void WebExtensionAPINotificationsHaiku::getAll(Ref<WebExtensionCallbackHandler>&& callback)
{
    send("getAll"_s, JSON::Object::create(), WTF::move(callback), answerJSONHaiku);
}

void WebExtensionAPINotificationsHaiku::getPermissionLevel(Ref<WebExtensionCallbackHandler>&& callback)
{
    send("getPermissionLevel"_s, JSON::Object::create(), WTF::move(callback), answerJSONHaiku);
}

void WebExtensionAPINotificationsHaiku::dispatchShown(const String& identifier)
{
    if (m_onShown)
        m_onShown->invokeListenersWithJSONArgument(JSON::Value::create(identifier)->toJSONString());
}
void WebExtensionAPINotificationsHaiku::dispatchClosed(const String& identifier, bool byUser)
{
    // invokeListenersWithJSONArgument() takes a two-argument call's first one as
    // a plain string, not JSON: the identifier would arrive in quotes.
    if (m_onClosed)
        m_onClosed->invokeListenersWithJSONArguments({ JSON::Value::create(identifier)->toJSONString(), JSON::Value::create(byUser)->toJSONString() });
}
void WebExtensionAPINotificationsHaiku::dispatchClicked(const String& identifier)
{
    if (m_onClicked)
        m_onClicked->invokeListenersWithJSONArgument(JSON::Value::create(identifier)->toJSONString());
}
void WebExtensionAPINotificationsHaiku::dispatchButtonClicked(const String& identifier, uint64_t buttonIndex)
{
    if (m_onButtonClicked)
        m_onButtonClicked->invokeListenersWithJSONArguments({ JSON::Value::create(identifier)->toJSONString(), JSON::Value::create(static_cast<double>(buttonIndex))->toJSONString() });
}
void WebExtensionContextProxy::dispatchNotificationsEventHaiku(WebExtensionEventListenerType type, const String& identifier, uint64_t buttonIndex)
{
    // A background page started again for the click (an event page) gets it
    // too: the list is the UI process's.
    if (!hasPermission(WebExtensionPermission::notifications()))
        return;
    enumerateNamespaceObjects([&](auto& namespaceObject) {
        if (type == WebExtensionEventListenerType::NotificationsOnClicked)
            namespaceObject.notificationsHaiku().dispatchClicked(identifier);
        else if (type == WebExtensionEventListenerType::NotificationsOnButtonClicked)
            namespaceObject.notificationsHaiku().dispatchButtonClicked(identifier, buttonIndex);
    });
}
WebExtensionAPIEvent& WebExtensionAPINotificationsHaiku::onButtonClicked()
{
    if (!m_onButtonClicked)
        lazyInitialize(m_onButtonClicked, WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::NotificationsOnButtonClicked));
    return *m_onButtonClicked;
}
WebExtensionAPIEvent& WebExtensionAPINotificationsHaiku::onClicked()
{
    if (!m_onClicked)
        lazyInitialize(m_onClicked, WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::NotificationsOnClicked));
    return *m_onClicked;
}
WebExtensionAPIEvent& WebExtensionAPINotificationsHaiku::onClosed()
{
    if (!m_onClosed)
        lazyInitialize(m_onClosed, WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::NotificationsOnClosed));
    return *m_onClosed;
}
WebExtensionAPIEvent& WebExtensionAPINotificationsHaiku::onShown()
{
    if (!m_onShown)
        m_onShown = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::NotificationsOnShown);
    return *m_onShown;
}
WebExtensionAPIEvent& WebExtensionAPINotificationsHaiku::onPermissionLevelChanged()
{
    if (!m_onPermissionLevelChanged)
        m_onPermissionLevelChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::NotificationsOnPermissionLevelChangedHaiku);
    return *m_onPermissionLevelChanged;
}
WebExtensionAPIEvent& WebExtensionAPINotificationsHaiku::onShowSettings()
{
    if (!m_onShowSettings)
        m_onShowSettings = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::NotificationsOnShowSettingsHaiku);
    return *m_onShowSettings;
}
}
#endif
