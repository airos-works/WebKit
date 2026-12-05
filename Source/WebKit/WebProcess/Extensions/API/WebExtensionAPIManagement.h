/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "JSWebExtensionAPIManagement.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include "WebExtensionError.h"
#include <wtf/CompletionHandler.h>
#include <wtf/JSONValues.h>

namespace WebKit {
class WebExtensionAPIManagement final : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIManagement, management, management);
public:
#if USE(SUMMIT_EXTENSIONS)
    // Enum objects and constants of Chrome's types and Firefox's schemas (WebExtensionAPIEnumsSummit.cpp).
    RefPtr<JSON::Object> enumExtensionType();
    RefPtr<JSON::Object> enumExtensionInstallType();
    RefPtr<JSON::Object> enumExtensionDisabledReason();
    RefPtr<JSON::Object> enumLaunchType();
#endif
    // getSelf, uninstallSelf and getPermissionWarningsByManifest need no
    // permission; the rest need management (isPropertyAllowed).
    bool isPropertyAllowed(const ASCIILiteral& propertyName, WebPage*);
    void getSelf(Ref<WebExtensionCallbackHandler>&&);
    void getAll(Ref<WebExtensionCallbackHandler>&&);
    void get(const String& identifier, Ref<WebExtensionCallbackHandler>&&);
    void setEnabled(const String& identifier, bool enabled, Ref<WebExtensionCallbackHandler>&&);
    void uninstall(const String& identifier, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&);
    void uninstallSelf(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&);
    void getPermissionWarningsById(const String& identifier, Ref<WebExtensionCallbackHandler>&&);
    void getPermissionWarningsByManifest(const String& manifest, Ref<WebExtensionCallbackHandler>&&);
    void install(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&);
    WebExtensionAPIEvent& onDisabled();
    WebExtensionAPIEvent& onEnabled();
    WebExtensionAPIEvent& onInstalled();
    WebExtensionAPIEvent& onUninstalled();
private:
    Ref<JSON::Object> selfInfo();
    // Asks the browser (WebExtensionContextAPIManagementHaiku.cpp); the answer is JSON.
    void sendManagementQuery(ASCIILiteral method, Ref<JSON::Object>&& arguments, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&&);
    RefPtr<WebExtensionAPIEvent> m_onDisabled;
    RefPtr<WebExtensionAPIEvent> m_onEnabled;
    RefPtr<WebExtensionAPIEvent> m_onInstalled;
    RefPtr<WebExtensionAPIEvent> m_onUninstalled;
};
}
SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIManagement, management);
#endif
