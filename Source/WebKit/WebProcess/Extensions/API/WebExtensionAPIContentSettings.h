/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIContentSettings.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include "WebExtensionAPIContentSetting.h"
#include <wtf/HashMap.h>
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.contentSettings, on the browser's per-site settings.
class WebExtensionAPIContentSettings : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIContentSettings, contentSettings, contentSettings);

public:
    WebExtensionAPIContentSetting& autoVerify() { return setting("autoVerify"_s); }
    WebExtensionAPIContentSetting& automaticDownloads() { return setting("automaticDownloads"_s); }
    WebExtensionAPIContentSetting& camera() { return setting("camera"_s); }
    WebExtensionAPIContentSetting& clipboard() { return setting("clipboard"_s); }
    WebExtensionAPIContentSetting& cookies() { return setting("cookies"_s); }
    WebExtensionAPIContentSetting& fullscreen() { return setting("fullscreen"_s); }
    WebExtensionAPIContentSetting& images() { return setting("images"_s); }
    WebExtensionAPIContentSetting& javascript() { return setting("javascript"_s); }
    WebExtensionAPIContentSetting& location() { return setting("location"_s); }
    WebExtensionAPIContentSetting& microphone() { return setting("microphone"_s); }
    WebExtensionAPIContentSetting& mouselock() { return setting("mouselock"_s); }
    WebExtensionAPIContentSetting& notifications() { return setting("notifications"_s); }
    WebExtensionAPIContentSetting& plugins() { return setting("plugins"_s); }
    WebExtensionAPIContentSetting& popups() { return setting("popups"_s); }
    WebExtensionAPIContentSetting& unsandboxedPlugins() { return setting("unsandboxedPlugins"_s); }
    RefPtr<JSON::Object> scopes();
    RefPtr<JSON::Object> enumAutoVerifyContentSetting();
    RefPtr<JSON::Object> enumClipboardContentSetting();
    RefPtr<JSON::Object> enumCookiesContentSetting();
    RefPtr<JSON::Object> enumImagesContentSetting();
    RefPtr<JSON::Object> enumJavascriptContentSetting();
    RefPtr<JSON::Object> enumLocationContentSetting();
    RefPtr<JSON::Object> enumPluginsContentSetting();
    RefPtr<JSON::Object> enumPopupsContentSetting();
    RefPtr<JSON::Object> enumNotificationsContentSetting();
    RefPtr<JSON::Object> enumFullscreenContentSetting();
    RefPtr<JSON::Object> enumMouselockContentSetting();
    RefPtr<JSON::Object> enumMicrophoneContentSetting();
    RefPtr<JSON::Object> enumCameraContentSetting();
    RefPtr<JSON::Object> enumSoundContentSetting();
    RefPtr<JSON::Object> enumPpapiBrokerContentSetting();
    RefPtr<JSON::Object> enumMultipleAutomaticDownloadsContentSetting();
    WebExtensionAPIContentSetting& setting(const String& name);

private:
    HashMap<String, Ref<WebExtensionAPIContentSetting>> m_settings;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIContentSettings, contentSettings);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
