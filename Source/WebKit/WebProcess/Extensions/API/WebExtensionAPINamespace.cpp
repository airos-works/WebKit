/*
 * Copyright (C) 2022-2026 Apple Inc. All rights reserved.
 * Copyright (C) 2026 Igalia S.L. All rights reserved.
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
#include "WebExtensionAPINamespace.h"

#if ENABLE(WK_WEB_EXTENSIONS)

#include "WebExtensionControllerProxy.h"
#include "WebExtensionPermission.h"
#if USE(SUMMIT_EXTENSIONS)
#include "WebExtensionPackageFamily.h"
#endif

#if ENABLE(INSPECTOR_EXTENSIONS) || ENABLE(WK_WEB_EXTENSIONS_SIDEBAR) || ENABLE(WK_WEB_EXTENSIONS_BOOKMARKS) || ENABLE(WK_WEB_EXTENSIONS_OFFSCREEN) || ENABLE(WK_WEB_EXTENSIONS_NOTIFICATIONS)
#include "WebPage.h"
#include <WebCore/Page.h>
#include <WebCore/Settings.h>
#endif

namespace WebKit {

static bool doesDictionaryExist(RefPtr<JSON::Object> value, const String& name, bool returningFalseIfEmpty = false)
{
    RefPtr object = value ? value->getObject(name) : nullptr;
    if (!object)
        return false;
    return !returningFalseIfEmpty || object->size();
}

#if ENABLE(INSPECTOR_EXTENSIONS) || USE(SUMMIT_EXTENSIONS)
static bool doesKeyExist(RefPtr<JSON::Object> value, const String& key)
{
    return value && !value->getString(key).isEmpty();
}
#endif

bool WebExtensionAPINamespace::isPropertyAllowed(const ASCIILiteral& name, WebPage* page)
{
    Ref extensionContext = this->extensionContext();
    if (extensionContext->isUnsupportedAPI(propertyPath(), name)) [[unlikely]]
        return false;

    if (name == "test"_s)
        return extensionContext->inTestingMode();

#if ENABLE(WK_WEB_EXTENSIONS_OFFSCREEN)
    // The offscreen document is not a full extension environment; only runtime and test are reachable from it.
    if (page && extensionContext->isOffscreenPage(*page))
        return name == "runtime"_s;

    if (name == "offscreen"_s)
        return page && page->corePage() && page->corePage()->settings().webExtensionOffscreenEnabled() && extensionContext->hasPermission("offscreen"_s);
#endif

    if (name == "action"_s)
        return extensionContext->supportsManifestVersion(3) && doesDictionaryExist(extensionContext->manifest(), "action"_s);

#if ENABLE(WK_WEB_EXTENSIONS_BOOKMARKS)
    if (name == "bookmarks"_s)
        return page->corePage()->settings().webExtensionBookmarksEnabled() && extensionContext->hasPermission("bookmarks"_s);
#endif

    if (name == "commands"_s) {
#if USE(SUMMIT_EXTENSIONS)
        // getAll() is valid even when the extension has no declared commands.
        return true;
#else
        return doesDictionaryExist(extensionContext->manifest(), "commands"_s);
#endif
    }

    if (name == "declarativeNetRequest"_s)
        return extensionContext->hasPermission(name) || extensionContext->hasPermission("declarativeNetRequestWithHostAccess"_s);

    if (name == "browserAction"_s)
        return !extensionContext->supportsManifestVersion(3) && doesDictionaryExist(extensionContext->manifest(), "browser_action"_s);

#if ENABLE(INSPECTOR_EXTENSIONS)
    if (name == "devtools"_s)
        return doesKeyExist(extensionContext->manifest(), "devtools_page"_s) && page && (page->isInspectorPage() || extensionContext->isInspectorBackgroundPage(*page));
#elif USE(SUMMIT_EXTENSIONS)
    // An extension's devtools_page and its panels' pages, while Summit's
    // developer tools are open for a tab (WebExtensionContextAPIDevToolsHaiku.cpp).
    if (name == "devtools"_s)
        return doesKeyExist(extensionContext->manifest(), "devtools_page"_s) && page && (extensionContext->isInspectorPage(*page) || extensionContext->isInspectorBackgroundPage(*page));
#else
    if (name == "devtools"_s)
        return false;
#endif

#if USE(SUMMIT_EXTENSIONS)
    if (name == "notifications"_s || name == "idle"_s)
        return extensionContext->hasPermission(name);
    // management.getSelf() and uninstallSelf() need no permission in Chrome
    // and Firefox; the namespace hides the rest (WebExtensionAPIManagement::isPropertyAllowed).
    if (name == "management"_s)
        return true;
#endif

#if USE(SUMMIT_EXTENSIONS)
    // chrome.system's members each have a permission (system.cpu, ...).
    if (name == "system"_s) {
        return extensionContext->hasPermission("system.cpu"_s) || extensionContext->hasPermission("system.memory"_s)
            || extensionContext->hasPermission("system.storage"_s) || extensionContext->hasPermission("system.display"_s);
    }
#endif

#if ENABLE(WK_WEB_EXTENSIONS_NOTIFICATIONS)
    if (name == "notifications"_s)
        return (extensionContext->inTestingMode() || (page && page->corePage() && page->corePage()->settings().webExtensionNotificationsEnabled())) && extensionContext->hasPermission("notifications"_s);
#endif

#if USE(SUMMIT_EXTENSIONS)
    // Firefox keeps page_action in Manifest V3 (Chrome drops it).
    if (name == "pageAction"_s) {
        if (!doesDictionaryExist(extensionContext->manifest(), "page_action"_s))
            return false;
        if (!extensionContext->supportsManifestVersion(3))
            return true;
        RefPtr manifest = extensionContext->manifest();
        for (auto key : { "browser_specific_settings"_s, "applications"_s }) {
            if (RefPtr settings = manifest ? manifest->getObject(key) : nullptr; settings && settings->getObject("gecko"_s))
                return true;
        }
        return false;
    }
    // omnibox for an extension with a keyword; Firefox's theme with the theme permission.
    if (name == "omnibox"_s)
        return doesDictionaryExist(extensionContext->manifest(), "omnibox"_s);
    if (name == "theme"_s)
        return extensionContext->hasPermission("theme"_s);
#endif
    if (name == "pageAction"_s)
        return !extensionContext->supportsManifestVersion(3) && doesDictionaryExist(extensionContext->manifest(), "page_action"_s);

#if ENABLE(WK_WEB_EXTENSIONS_SIDEBAR)
    // If the extension requests both sidePanel and sidebarAction, we will give them sidebarAction --
    // we check in sidePanel that there is no sidebar_action key, but we do not check in sidebarAction
    // that there is no sidePanel permission
    if (name == "sidePanel"_s)
        return page && page->corePage() && page->corePage()->settings().webExtensionSidebarEnabled() && extensionContext->hasPermission("sidePanel"_s) && !doesDictionaryExist(extensionContext->manifest(), "sidebar_action"_s, true);
    if (name == "sidebarAction"_s)
        return page && page->corePage() && page->corePage()->settings().webExtensionSidebarEnabled() && doesDictionaryExist(extensionContext->manifest(), "sidebar_action"_s, true);
#endif // ENABLE(WK_WEB_EXTENSIONS_SIDEBAR)

#if USE(SUMMIT_EXTENSIONS)
    // Firefox's sidebarAction, for an extension with a sidebar_action.
    if (name == "sidebarAction"_s)
        return doesDictionaryExist(extensionContext->manifest(), "sidebar_action"_s, true);
    // Chrome's sidePanel, for an extension with the permission.
    if (name == "sidePanel"_s)
        return extensionContext->hasPermission("sidePanel"_s);
    if (name == "menus"_s || name == "contextMenus"_s)
        return extensionContext->hasPermission("menus"_s) || extensionContext->hasPermission("contextMenus"_s);
    // Firefox's contentScripts: every Manifest V2 extension has it (uBlock
    // Origin 1.76 needs it to start).
    // Firefox keeps it in Manifest V3 too.
    if (name == "contentScripts"_s)
        return !extensionContext->supportsManifestVersion(3)
            || webExtensionPackageFamily(extensionContext->uniqueIdentifier(), extensionContext->manifest().get()) == WebExtensionPackageFamily::Firefox;
#endif

    if (name == "storage"_s)
        return extensionContext->hasPermission(name) || extensionContext->hasPermission("unlimitedStorage"_s);

    if (name == "dom"_s || name == "extension"_s || name == "extensionTypes"_s || name == "i18n"_s || name == "permissions"_s || name == "runtime"_s || name == "tabs"_s || name == "windows"_s)
        return true;

#if USE(SUMMIT_EXTENSIONS)
    // Enum objects only, in every extension page as in Chrome and Firefox.
    if (name == "events"_s || name == "types"_s)
        return true;
    // Firefox's clipboard.setImageData (Chrome's clipboard is ChromeOS's).
    if (name == "clipboard"_s)
        return isFirefoxWebExtensionPackage(extensionContext->uniqueIdentifier()) && extensionContext->hasPermission("clipboardWrite"_s);
#endif

    // The rest of the property names marked dynamic in WebExtensionAPINamespace.idl match permission names.
    // Check for the permission to determine if the property is allowed to be accessed.
    return extensionContext->hasPermission(name);
}

WebExtensionAPIAction& WebExtensionAPINamespace::action() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/action

    if (!m_action)
        lazyInitialize(m_action, WebExtensionAPIAction::create(*this));

    return *m_action;
}

WebExtensionAPIAlarms& WebExtensionAPINamespace::alarms() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/alarms

    if (!m_alarms)
        lazyInitialize(m_alarms, WebExtensionAPIAlarms::create(*this));

    return *m_alarms;
}

WebExtensionAPIExtensionTypes& WebExtensionAPINamespace::extensionTypes() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/extensionTypes

    if (!m_extensionTypes)
        lazyInitialize(m_extensionTypes, WebExtensionAPIExtensionTypes::create(*this));

    return *m_extensionTypes;
}

WebExtensionAPICommands& WebExtensionAPINamespace::commands() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/commands

    if (!m_commands)
        lazyInitialize(m_commands, WebExtensionAPICommands::create(*this));

    return *m_commands;
}

WebExtensionAPIMenus& WebExtensionAPINamespace::menus() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/menus

    if (!m_menus)
        lazyInitialize(m_menus, WebExtensionAPIMenus::create(*this));

    return *m_menus;
}

WebExtensionAPICookies& WebExtensionAPINamespace::cookies() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/cookies

    if (!m_cookies)
        lazyInitialize(m_cookies, WebExtensionAPICookies::create(*this));

    return *m_cookies;
}

WebExtensionAPIExtension& WebExtensionAPINamespace::extension() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/extension

    if (!m_extension)
        lazyInitialize(m_extension, WebExtensionAPIExtension::create(*this));

    return *m_extension;
}


WebExtensionAPILocalization& WebExtensionAPINamespace::i18n()
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/i18n

    if (!m_i18n)
        lazyInitialize(m_i18n, WebExtensionAPILocalization::create(*this));

    return *m_i18n;
}

WebExtensionAPIDeclarativeNetRequest& WebExtensionAPINamespace::declarativeNetRequest() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/declarativeNetRequest

    if (!m_declarativeNetRequest)
        lazyInitialize(m_declarativeNetRequest, WebExtensionAPIDeclarativeNetRequest::create(*this));

    return *m_declarativeNetRequest;
}

#if PLATFORM(COCOA)
#if ENABLE(INSPECTOR_EXTENSIONS)
WebExtensionAPIDevTools& WebExtensionAPINamespace::devtools() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/devtools

    if (!m_devtools)
        lazyInitialize(m_devtools, WebExtensionAPIDevTools::create(*this));

    return *m_devtools;
}
#endif // ENABLE(INSPECTOR_EXTENSIONS)

WebExtensionAPIDOM& WebExtensionAPINamespace::dom() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/dom

    if (!m_dom)
        lazyInitialize(m_dom, WebExtensionAPIDOM::create(*this));

    return *m_dom;
}




WebExtensionAPINotifications& WebExtensionAPINamespace::notifications() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/notifications

    if (!m_notifications)
        lazyInitialize(m_notifications, WebExtensionAPINotifications::create(*this));

    return *m_notifications;
}

#endif // PLATFORM(COCOA)

#if ENABLE(WK_WEB_EXTENSIONS_OFFSCREEN)
WebExtensionAPIOffscreen& WebExtensionAPINamespace::offscreen() LIFETIME_BOUND
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/offscreen

    if (!m_offscreen)
        lazyInitialize(m_offscreen, WebExtensionAPIOffscreen::create(*this));

    return *m_offscreen;
}
#endif

#if USE(SUMMIT_EXTENSIONS)
WebExtensionAPIDownloads& WebExtensionAPINamespace::downloads()
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/downloads

    if (!m_downloads)
        lazyInitialize(m_downloads, WebExtensionAPIDownloads::create(*this));
    return *m_downloads;
}

WebExtensionAPIFind& WebExtensionAPINamespace::find()
{
    if (!m_find)
        lazyInitialize(m_find, WebExtensionAPIFind::create(*this));
    return *m_find;
}

WebExtensionAPIIdle& WebExtensionAPINamespace::idle()
{
    if (!m_idle)
        lazyInitialize(m_idle, WebExtensionAPIIdle::create(*this));
    return *m_idle;
}

WebExtensionAPIClipboardHaiku& WebExtensionAPINamespace::clipboardHaiku()
{
    if (!m_clipboardHaiku)
        lazyInitialize(m_clipboardHaiku, WebExtensionAPIClipboardHaiku::create(*this));
    return *m_clipboardHaiku;
}

WebExtensionAPIEvents& WebExtensionAPINamespace::events()
{
    if (!m_events)
        lazyInitialize(m_events, WebExtensionAPIEvents::create(*this));
    return *m_events;
}

WebExtensionAPITypes& WebExtensionAPINamespace::types()
{
    if (!m_types)
        lazyInitialize(m_types, WebExtensionAPITypes::create(*this));
    return *m_types;
}

WebExtensionAPIManagement& WebExtensionAPINamespace::management()
{
    if (!m_management)
        lazyInitialize(m_management, WebExtensionAPIManagement::create(*this));
    return *m_management;
}

WebExtensionAPIDevToolsHaiku& WebExtensionAPINamespace::devtoolsHaiku()
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/devtools
    if (!m_devtoolsHaiku)
        lazyInitialize(m_devtoolsHaiku, WebExtensionAPIDevToolsHaiku::create(*this));
    return *m_devtoolsHaiku;
}

WebExtensionAPINotificationsHaiku& WebExtensionAPINamespace::notificationsHaiku()
{
    if (!m_notificationsHaiku)
        lazyInitialize(m_notificationsHaiku, WebExtensionAPINotificationsHaiku::create(*this));
    return *m_notificationsHaiku;
}

WebExtensionAPIProxy& WebExtensionAPINamespace::proxy()
{
    if (!m_proxy)
        lazyInitialize(m_proxy, WebExtensionAPIProxy::create(*this));
    return *m_proxy;
}

WebExtensionAPIPrivacy& WebExtensionAPINamespace::privacy()
{
    if (!m_privacy)
        lazyInitialize(m_privacy, WebExtensionAPIPrivacy::create(*this));
    return *m_privacy;
}

WebExtensionAPIHistory& WebExtensionAPINamespace::history()
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/history

    if (!m_history)
        lazyInitialize(m_history, WebExtensionAPIHistory::create(*this));
    return *m_history;
}

WebExtensionAPIBookmarksHaiku& WebExtensionAPINamespace::bookmarks()
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/bookmarks

    if (!m_bookmarksHaiku)
        lazyInitialize(m_bookmarksHaiku, WebExtensionAPIBookmarksHaiku::create(*this));
    return *m_bookmarksHaiku;
}

WebExtensionAPITts& WebExtensionAPINamespace::tts()
{
    if (!m_tts)
        lazyInitialize(m_tts, WebExtensionAPITts::create(*this));
    return *m_tts;
}

WebExtensionAPIDeclarativeContent& WebExtensionAPINamespace::declarativeContent()
{
    if (!m_declarativeContent)
        lazyInitialize(m_declarativeContent, WebExtensionAPIDeclarativeContent::create(*this));
    return *m_declarativeContent;
}

WebExtensionAPITopSites& WebExtensionAPINamespace::topSites()
{
    if (!m_topSites)
        lazyInitialize(m_topSites, WebExtensionAPITopSites::create(*this));
    return *m_topSites;
}

WebExtensionAPIPublicSuffix& WebExtensionAPINamespace::publicSuffix()
{
    if (!m_publicSuffix)
        lazyInitialize(m_publicSuffix, WebExtensionAPIPublicSuffix::create(*this));
    return *m_publicSuffix;
}

WebExtensionAPIReadingList& WebExtensionAPINamespace::readingList()
{
    if (!m_readingList)
        lazyInitialize(m_readingList, WebExtensionAPIReadingList::create(*this));
    return *m_readingList;
}

WebExtensionAPIPower& WebExtensionAPINamespace::power()
{
    if (!m_power)
        lazyInitialize(m_power, WebExtensionAPIPower::create(*this));
    return *m_power;
}

WebExtensionAPISystem& WebExtensionAPINamespace::system()
{
    if (!m_system)
        lazyInitialize(m_system, WebExtensionAPISystem::create(*this));
    return *m_system;
}

WebExtensionAPIFontSettings& WebExtensionAPINamespace::fontSettings()
{
    if (!m_fontSettings)
        lazyInitialize(m_fontSettings, WebExtensionAPIFontSettings::create(*this));
    return *m_fontSettings;
}

WebExtensionAPIPageCapture& WebExtensionAPINamespace::pageCapture()
{
    if (!m_pageCapture)
        lazyInitialize(m_pageCapture, WebExtensionAPIPageCapture::create(*this));
    return *m_pageCapture;
}

WebExtensionAPIDns& WebExtensionAPINamespace::dns()
{
    if (!m_dns)
        lazyInitialize(m_dns, WebExtensionAPIDns::create(*this));
    return *m_dns;
}

WebExtensionAPIBrowserSettings& WebExtensionAPINamespace::browserSettings()
{
    if (!m_browserSettings)
        lazyInitialize(m_browserSettings, WebExtensionAPIBrowserSettings::create(*this));
    return *m_browserSettings;
}

WebExtensionAPICaptivePortal& WebExtensionAPINamespace::captivePortal()
{
    if (!m_captivePortal)
        lazyInitialize(m_captivePortal, WebExtensionAPICaptivePortal::create(*this));
    return *m_captivePortal;
}

WebExtensionAPIContentSettings& WebExtensionAPINamespace::contentSettings()
{
    if (!m_contentSettings)
        lazyInitialize(m_contentSettings, WebExtensionAPIContentSettings::create(*this));
    return *m_contentSettings;
}

WebExtensionAPITabCapture& WebExtensionAPINamespace::tabCapture()
{
    if (!m_tabCapture)
        lazyInitialize(m_tabCapture, WebExtensionAPITabCapture::create(*this));
    return *m_tabCapture;
}

WebExtensionAPIDesktopCapture& WebExtensionAPINamespace::desktopCapture()
{
    if (!m_desktopCapture)
        lazyInitialize(m_desktopCapture, WebExtensionAPIDesktopCapture::create(*this));
    return *m_desktopCapture;
}

WebExtensionAPISearch& WebExtensionAPINamespace::search()
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/search

    if (!m_search)
        lazyInitialize(m_search, WebExtensionAPISearch::create(*this));
    return *m_search;
}

WebExtensionAPIBrowsingData& WebExtensionAPINamespace::browsingData()
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/browsingData

    if (!m_browsingData)
        lazyInitialize(m_browsingData, WebExtensionAPIBrowsingData::create(*this));
    return *m_browsingData;
}

WebExtensionAPISessions& WebExtensionAPINamespace::sessions()
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/sessions

    if (!m_sessions)
        lazyInitialize(m_sessions, WebExtensionAPISessions::create(*this));
    return *m_sessions;
}

WebExtensionAPIContextualIdentities& WebExtensionAPINamespace::contextualIdentities()
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/contextualIdentities

    if (!m_contextualIdentities)
        lazyInitialize(m_contextualIdentities, WebExtensionAPIContextualIdentities::create(*this));
    return *m_contextualIdentities;
}

WebExtensionAPISidebarActionHaiku& WebExtensionAPINamespace::sidebarAction()
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/sidebarAction

    if (!m_sidebarActionHaiku)
        lazyInitialize(m_sidebarActionHaiku, WebExtensionAPISidebarActionHaiku::create(*this));
    return *m_sidebarActionHaiku;
}

WebExtensionAPISidebarActionHaiku& WebExtensionAPINamespace::sidePanel()
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/sidePanel

    if (!m_sidePanelHaiku) {
        lazyInitialize(m_sidePanelHaiku, WebExtensionAPISidebarActionHaiku::create(*this));
        m_sidePanelHaiku->setSidePanel();
    }
    return *m_sidePanelHaiku;
}

WebExtensionAPIDebuggerHaiku& WebExtensionAPINamespace::debuggerHaiku()
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/debugger

    if (!m_debuggerHaiku)
        lazyInitialize(m_debuggerHaiku, WebExtensionAPIDebuggerHaiku::create(*this));
    return *m_debuggerHaiku;
}

WebExtensionAPIDOMHaiku& WebExtensionAPINamespace::domHaiku()
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/dom

    if (!m_domHaiku)
        lazyInitialize(m_domHaiku, WebExtensionAPIDOMHaiku::create(*this));
    return *m_domHaiku;
}

WebExtensionAPITabGroups& WebExtensionAPINamespace::tabGroups()
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/tabGroups

    if (!m_tabGroups)
        lazyInitialize(m_tabGroups, WebExtensionAPITabGroups::create(*this));
    return *m_tabGroups;
}

WebExtensionAPIIdentity& WebExtensionAPINamespace::identity()
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/identity

    if (!m_identity)
        lazyInitialize(m_identity, WebExtensionAPIIdentity::create(*this));
    return *m_identity;
}

WebExtensionAPIAction& WebExtensionAPINamespace::pageAction() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/pageAction

    if (!m_pageAction) {
        Ref pageAction = WebExtensionAPIAction::create(*this);
        pageAction->setIsPageAction(*this);
        m_pageAction = WTF::move(pageAction);
    }
    return *m_pageAction;
}

WebExtensionAPIOmnibox& WebExtensionAPINamespace::omnibox()
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/omnibox

    if (!m_omnibox)
        lazyInitialize(m_omnibox, WebExtensionAPIOmnibox::create(*this));
    return *m_omnibox;
}

WebExtensionAPITheme& WebExtensionAPINamespace::theme()
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/theme

    if (!m_theme)
        lazyInitialize(m_theme, WebExtensionAPITheme::create(*this));
    return *m_theme;
}

WebExtensionAPIUserScripts& WebExtensionAPINamespace::userScripts()
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/userScripts

    if (!m_userScripts)
        lazyInitialize(m_userScripts, WebExtensionAPIUserScripts::create(*this));
    return *m_userScripts;
}

WebExtensionAPIContentScriptsHaiku& WebExtensionAPINamespace::contentScriptsHaiku()
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/contentScripts

    if (!m_contentScriptsHaiku)
        lazyInitialize(m_contentScriptsHaiku, WebExtensionAPIContentScriptsHaiku::create(*this));
    return *m_contentScriptsHaiku;
}
#endif

WebExtensionAPIPermissions& WebExtensionAPINamespace::permissions() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/permissions

    if (!m_permissions)
        lazyInitialize(m_permissions, WebExtensionAPIPermissions::create(*this));

    return *m_permissions;
}

WebExtensionAPIRuntime& WebExtensionAPINamespace::runtime()
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/runtime

    if (!m_runtime) {
        m_runtime = WebExtensionAPIRuntime::create(contentWorldType(), protect(extensionContext()));
        m_runtime->setPropertyPath("runtime"_s, this);
    }

    return *m_runtime;
}

WebExtensionAPIScripting& WebExtensionAPINamespace::scripting() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/scripting

    if (!m_scripting)
        lazyInitialize(m_scripting, WebExtensionAPIScripting::create(*this));

    return *m_scripting;
}

#if PLATFORM(COCOA)
#if ENABLE(WK_WEB_EXTENSIONS_SIDEBAR)
WebExtensionAPISidePanel& WebExtensionAPINamespace::sidePanel() LIFETIME_BOUND
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/sidePanel

    if (!m_sidePanel)
        lazyInitialize(m_sidePanel, WebExtensionAPISidePanel::create(*this));

    return *m_sidePanel;
}

WebExtensionAPISidebarAction& WebExtensionAPINamespace::sidebarAction() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/sidebarAction

    if (!m_sidebarAction)
        lazyInitialize(m_sidebarAction, WebExtensionAPISidebarAction::create(*this));

    return *m_sidebarAction;
}
#endif

#if ENABLE(WK_WEB_EXTENSIONS_BOOKMARKS)
WebExtensionAPIBookmarks& WebExtensionAPINamespace::bookmarks() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/bookmarks

    if (!m_bookmarks)
        lazyInitialize(m_bookmarks, WebExtensionAPIBookmarks::create(*this));

    return *m_bookmarks;
}
#endif


#endif

WebExtensionAPITabs& WebExtensionAPINamespace::tabs() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs

    if (!m_tabs)
        lazyInitialize(m_tabs, WebExtensionAPITabs::create(*this));

    return *m_tabs;
}

WebExtensionAPIStorage& WebExtensionAPINamespace::storage() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/storage

    if (!m_storage)
        lazyInitialize(m_storage, WebExtensionAPIStorage::create(*this));

    return *m_storage;
}

WebExtensionAPIWebNavigation& WebExtensionAPINamespace::webNavigation() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/webNavigation

    if (!m_webNavigation)
        lazyInitialize(m_webNavigation, WebExtensionAPIWebNavigation::create(*this));

    return *m_webNavigation;
}

WebExtensionAPIWebRequest& WebExtensionAPINamespace::webRequest() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/webRequest

    if (!m_webRequest)
        lazyInitialize(m_webRequest, WebExtensionAPIWebRequest::create(*this));

    return *m_webRequest;
}

WebExtensionAPITest& WebExtensionAPINamespace::test() LIFETIME_BOUND
{
    // Documentation: None (Testing Only)

    if (!m_test)
        lazyInitialize(m_test, WebExtensionAPITest::create(*this));

    return *m_test;
}

WebExtensionAPIWindows& WebExtensionAPINamespace::windows() LIFETIME_BOUND
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/windows

    if (!m_windows)
        lazyInitialize(m_windows, WebExtensionAPIWindows::create(*this));

    return *m_windows;
}



} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS)
