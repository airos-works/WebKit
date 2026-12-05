/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "WebExtensionPrivacySettingsHaiku.h"
#include <wtf/HashMap.h>
#include <wtf/RefPtr.h>
#include <wtf/WeakPtr.h>
#include <wtf/Function.h>
#include <wtf/JSONValues.h>
#include <wtf/TZoneMalloc.h>
#include <wtf/text/WTFString.h>

namespace WebKit {
class WebExtensionContext;
class WebExtensionController;
class WebPageProxy;
class WebExtensionPrivacyControllerHaiku {
    friend void setExtensionPrivacyHandlerHaiku(Function<void(const String&, const String&)>&&);
    WTF_MAKE_TZONE_ALLOCATED(WebExtensionPrivacyControllerHaiku);
public:
    explicit WebExtensionPrivacyControllerHaiku(WebExtensionController&);
    ~WebExtensionPrivacyControllerHaiku();
    // Every controller, after the browser's own values changed.
    static void refreshAll();
    void addPage(WebPageProxy&);
    void removePage(WebPageProxy&);
    void refresh();
    void shutdown();
    bool hasPrivatePages() const;
    Ref<JSON::Object> details(WebExtensionContext&, WebExtensionPrivacySettingHaiku, bool incognito);
    void setSessionValue(WebExtensionContext&, WebExtensionPrivacySettingHaiku, std::optional<bool>);
    // chrome.proxy.settings (WebExtensionContextAPIProxyHaiku.cpp).
    Ref<JSON::Object> proxyDetails(WebExtensionContext&, bool incognito);
private:
    RefPtr<WebExtensionContext> proxyWinner(bool incognito);
    Ref<JSON::Object> proxyDetails(WebExtensionContext&, bool incognito, const RefPtr<WebExtensionContext>& winner);
    void refreshProxy();
    struct Winner {
        RefPtr<WebExtensionContext> context;
        std::optional<WebExtensionPrivacyValueHaiku> value;
    };
    bool isPrivate(WebPageProxy&) const;
    Winner winner(WebExtensionPrivacySettingHaiku, bool incognito);
    Ref<JSON::Object> details(WebExtensionContext&, WebExtensionPrivacySettingHaiku, bool incognito, const Winner&);
    void apply(WebPageProxy&, const Winner& prediction, const Winner& hyperlink);
    void applyBrowserSettings(const std::array<std::array<Winner, 2>, webExtensionPrivacySettingCountHaiku>&);
    bool isControllable(WebExtensionPrivacySettingHaiku) const;
    void dispatch(WebExtensionContext&, WebExtensionPrivacySettingHaiku, const String&, bool incognito);

    WebExtensionController& m_controller;
    WeakPtr<WebPageProxy> m_defaultBrowserPage;
    HashMap<String, WebExtensionPrivacyValuesHaiku> m_sessionValues;
    // Two per setting (normal, private); a Vector, as HashMap bounds its values' size.
    HashMap<uint64_t, Vector<String>> m_eventDetails;
    std::array<bool, webExtensionPrivacySettingCountHaiku> m_defaults;
    String m_browserSettingsState;
    bool m_hadPrivatePages { false };
    bool m_refreshing { false };
    bool m_refreshAgain { false };
    bool m_stopped { false };
    HashMap<uint64_t, String> m_proxyEventDetails;
    String m_proxyHostState;
};
// The browser's handler of extension-controlled proxy settings: the winning
// extensions' values (JSON, empty for none) and names, for normal and private
// pages; called on the main run loop when they change.
void setExtensionProxyHandlerHaiku(Function<void(const String& regularJSON, const String& regularExtension,
    const String& privateJSON, const String& privateExtension)>&&);
void notifyExtensionProxyHaiku(const String& regularJSON, const String& regularExtension, const String& privateJSON, const String& privateExtension);
// The privacy settings the browser applies itself (passwords, autofill,
// third-party cookies, fingerprinting, tracker blocking): the user's own
// values (setting name -> boolean; GPC and HTTPS-Only too, read-only for
// extensions), and the handler that gets the values in force for normal and
// for private pages (the same form, extensions' values over the user's)
// whenever they change. Without a handler, those settings are not
// controllable. Main run loop.
void setExtensionPrivacyDefaultsHaiku(const String& json);
void setExtensionPrivacyHandlerHaiku(Function<void(const String& regularJSON, const String& privateJSON)>&&);
}
#endif
