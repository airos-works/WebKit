/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIBrowserSettings.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "WebExtensionAPICaptivePortal.h"
#include "WebExtensionAPINamespacesHaiku.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include <wtf/text/MakeString.h>

namespace WebKit {

// browserSettings, browserSettings.colorManagement and captivePortal's
// canonicalURL: BrowserSetting objects that send "browserSettings.get" (set,
// clear) with the setting's full name; the UI process answers.

WebExtensionAPIBrowserSettingHaiku& WebExtensionAPIBrowserSettings::setting(const String& name)
{
    return m_settings.ensure(name, [&] {
        return WebExtensionAPIBrowserSettingHaiku::create(*this, makeString("browserSettings."_s, name), name);
    }).iterator->value.get();
}

WebExtensionAPIBrowserSettingsColorManagement& WebExtensionAPIBrowserSettings::colorManagement()
{
    if (!m_colorManagement)
        m_colorManagement = WebExtensionAPIBrowserSettingsColorManagement::create(*this);
    return *m_colorManagement;
}

RefPtr<WebExtensionAPIBrowserSettingHaiku> WebExtensionAPIBrowserSettings::settingIfCreated(const String& fullName)
{
    if (fullName.startsWith("browserSettings.colorManagement."_s))
        return m_colorManagement ? m_colorManagement->settingIfCreated(fullName) : nullptr;
    if (!fullName.startsWith("browserSettings."_s))
        return nullptr;
    auto entry = m_settings.find(fullName.substring(16));
    return entry == m_settings.end() ? nullptr : RefPtr { entry->value.ptr() };
}

WebExtensionAPIBrowserSettingHaiku& WebExtensionAPIBrowserSettingsColorManagement::setting(const String& name)
{
    return m_settings.ensure(name, [&] {
        return WebExtensionAPIBrowserSettingHaiku::create(*this, makeString("browserSettings.colorManagement."_s, name), name);
    }).iterator->value.get();
}

RefPtr<WebExtensionAPIBrowserSettingHaiku> WebExtensionAPIBrowserSettingsColorManagement::settingIfCreated(const String& fullName)
{
    auto entry = m_settings.find(fullName.substring(32));
    return entry == m_settings.end() ? nullptr : RefPtr { entry->value.ptr() };
}

void WebExtensionAPIBrowserSettingHaiku::send(ASCIILiteral operation, RefPtr<JSON::Value> details, bool required, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = extensionNamespaceDetailsHaiku(WTF::move(details), "details"_s, required, exception);
    if (!object)
        return;
    if (operation == "set"_s && !object->getValue("value"_s)) {
        exception = toErrorString(nullString(), "details"_s, "it needs a value"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    arguments->setString("setting"_s, m_fullName);
    arguments->setObject("details"_s, object.releaseNonNull());
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), makeString("browserSettings."_s, operation), WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIBrowserSettingHaiku::get(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("get"_s, WTF::move(details), false, WTF::move(callback), exception);
}

void WebExtensionAPIBrowserSettingHaiku::set(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("set"_s, WTF::move(details), true, WTF::move(callback), exception);
}

void WebExtensionAPIBrowserSettingHaiku::clear(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("clear"_s, WTF::move(details), false, WTF::move(callback), exception);
}

WebExtensionAPIEvent& WebExtensionAPIBrowserSettingHaiku::onChange()
{
    if (!m_onChange)
        m_onChange = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::BrowserSettingOnChangeHaiku);
    return *m_onChange;
}

void WebExtensionAPICaptivePortal::getState(Ref<WebExtensionCallbackHandler>&& callback)
{
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), "captivePortal.getState"_s, JSON::Object::create(), WTF::move(callback));
}

void WebExtensionAPICaptivePortal::getLastChecked(Ref<WebExtensionCallbackHandler>&& callback)
{
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), "captivePortal.getLastChecked"_s, JSON::Object::create(), WTF::move(callback));
}

WebExtensionAPIBrowserSettingHaiku& WebExtensionAPICaptivePortal::canonicalURL()
{
    if (!m_canonicalURL)
        m_canonicalURL = WebExtensionAPIBrowserSettingHaiku::create(*this, "captivePortal.canonicalURL"_s, "canonicalURL"_s);
    return *m_canonicalURL;
}

RefPtr<WebExtensionAPIBrowserSettingHaiku> WebExtensionAPICaptivePortal::settingIfCreated(const String& fullName)
{
    return fullName == "captivePortal.canonicalURL"_s ? m_canonicalURL : nullptr;
}

WebExtensionAPIEvent& WebExtensionAPICaptivePortal::onStateChanged()
{
    if (!m_onStateChanged)
        m_onStateChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::CaptivePortalOnStateChangedHaiku);
    return *m_onStateChanged;
}

WebExtensionAPIEvent& WebExtensionAPICaptivePortal::onConnectivityAvailable()
{
    if (!m_onConnectivityAvailable)
        m_onConnectivityAvailable = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::CaptivePortalOnConnectivityAvailableHaiku);
    return *m_onConnectivityAvailable;
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
