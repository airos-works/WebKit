/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "JSWebExtensionAPINotificationsHaiku.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/Function.h>
#include <wtf/JSONValues.h>

namespace WebKit {
class WebExtensionAPINotificationsHaiku final : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPINotificationsHaiku, notificationsHaiku, notifications);
public:
#if USE(SUMMIT_EXTENSIONS)
    // Enum objects and constants of Chrome's types and Firefox's schemas (WebExtensionAPIEnumsSummit.cpp).
    RefPtr<JSON::Object> enumTemplateType();
    RefPtr<JSON::Object> enumPermissionLevel();
#endif
    void createNotification(const String& identifier, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void update(const String& identifier, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void clear(const String& identifier, Ref<WebExtensionCallbackHandler>&&);
    void getAll(Ref<WebExtensionCallbackHandler>&&);
    void getPermissionLevel(Ref<WebExtensionCallbackHandler>&&);
    WebExtensionAPIEvent& onButtonClicked();
    WebExtensionAPIEvent& onClicked();
    WebExtensionAPIEvent& onClosed();
    WebExtensionAPIEvent& onShown();
    WebExtensionAPIEvent& onPermissionLevelChanged();
    WebExtensionAPIEvent& onShowSettings();
    void dispatchShown(const String& identifier);
    void dispatchClosed(const String& identifier, bool byUser);
    void dispatchClicked(const String& identifier);
    void dispatchButtonClicked(const String& identifier, uint64_t buttonIndex);
private:
    // Each call is "summit.notifications.METHOD" in the SidebarActionHaiku
    // message: the notifications are the UI process's, one list for all of the
    // extension's processes (WebExtensionContextUIHaiku.cpp).
    void send(const String& method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&&, Function<void(WebExtensionCallbackHandler&, const String& resultJSON)>&&);
    RefPtr<WebExtensionAPIEvent> m_onPermissionLevelChanged;
    RefPtr<WebExtensionAPIEvent> m_onShowSettings;
    RefPtr<WebExtensionAPIEvent> m_onButtonClicked;
    RefPtr<WebExtensionAPIEvent> m_onClicked;
    RefPtr<WebExtensionAPIEvent> m_onClosed;
    RefPtr<WebExtensionAPIEvent> m_onShown;
};
}
SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPINotificationsHaiku, notificationsHaiku);
#endif
