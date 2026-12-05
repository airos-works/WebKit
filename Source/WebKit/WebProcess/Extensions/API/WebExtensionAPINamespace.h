/*
 * Copyright (C) 2022-2025 Apple Inc. All rights reserved.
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

#pragma once

#if ENABLE(WK_WEB_EXTENSIONS)

#include "JSWebExtensionAPINamespace.h"
#if USE(APPLE_INTERNAL_SDK) && __has_include(<WebKitAdditions/WebExtensionAPINamespaceAdditionsPrefix.h>)
#include <WebKitAdditions/WebExtensionAPINamespaceAdditionsPrefix.h>
#endif
#include "WebExtensionAPIAction.h"
#include "WebExtensionAPIAlarms.h"
#if ENABLE(WK_WEB_EXTENSIONS_BOOKMARKS)
#include "WebExtensionAPIBookmarks.h"
#endif
#include "WebExtensionAPICommands.h"
#include "WebExtensionAPICookies.h"
#include "WebExtensionAPIDOM.h"
#include "WebExtensionAPIDeclarativeNetRequest.h"
#include "WebExtensionAPIDevTools.h"
#include "WebExtensionAPIExtension.h"
#include "WebExtensionAPIExtensionTypes.h"
#include "WebExtensionAPILocalization.h"
#include "WebExtensionAPIMenus.h"
#include "WebExtensionAPINotifications.h"
#include "WebExtensionAPIObject.h"
#include "WebExtensionAPIOffscreen.h"
#include "WebExtensionAPIPermissions.h"
#if USE(SUMMIT_EXTENSIONS)
#include "WebExtensionAPIDevToolsHaiku.h"
#include "WebExtensionAPIDownloads.h"
#include "WebExtensionAPIFind.h"
#include "WebExtensionAPIIdle.h"
#include "WebExtensionAPIManagement.h"
#include "WebExtensionAPINotificationsHaiku.h"
#include "WebExtensionAPIPrivacy.h"
#include "WebExtensionAPIProxy.h"
#include "WebExtensionAPIUserScripts.h"
#include "WebExtensionAPIContentScriptsHaiku.h"
#include "WebExtensionAPIHistory.h"
#include "WebExtensionAPIBookmarksHaiku.h"
#include "WebExtensionAPISearch.h"
#include "WebExtensionAPIBrowsingData.h"
#include "WebExtensionAPISessions.h"
#include "WebExtensionAPIContextualIdentities.h"
#include "WebExtensionAPITabGroups.h"
#include "WebExtensionAPISidebarActionHaiku.h"
#include "WebExtensionAPIDebuggerHaiku.h"
#include "WebExtensionAPIDOMHaiku.h"
#include "WebExtensionAPITts.h"
#include "WebExtensionAPIDeclarativeContent.h"
#include "WebExtensionAPITopSites.h"
#include "WebExtensionAPIPublicSuffix.h"
#include "WebExtensionAPIReadingList.h"
#include "WebExtensionAPIPower.h"
#include "WebExtensionAPISystem.h"
#include "WebExtensionAPIFontSettings.h"
#include "WebExtensionAPIPageCapture.h"
#include "WebExtensionAPIDns.h"
#include "WebExtensionAPIBrowserSettings.h"
#include "WebExtensionAPICaptivePortal.h"
#include "WebExtensionAPIContentSettings.h"
#include "WebExtensionAPITabCapture.h"
#include "WebExtensionAPIDesktopCapture.h"
#include "WebExtensionAPIIdentity.h"
// The namespaces that only hold enum objects (#360).
#include "WebExtensionAPIClipboardHaiku.h"
#include "WebExtensionAPIEvents.h"
#include "WebExtensionAPITypes.h"
#include "WebExtensionAPIOmnibox.h"
#include "WebExtensionAPITheme.h"
#endif
#include "WebExtensionAPIRuntime.h"
#include "WebExtensionAPIScripting.h"
#include "WebExtensionAPISidePanel.h"
#include "WebExtensionAPISidebarAction.h"
#include "WebExtensionAPIStorage.h"
#include "WebExtensionAPITabs.h"
#include "WebExtensionAPITest.h"
#include "WebExtensionAPIWebNavigation.h"
#include "WebExtensionAPIWebRequest.h"
#include "WebExtensionAPIWindows.h"

namespace WebKit {

class WebExtensionAPIExtension;
class WebExtensionAPIRuntime;

class WebExtensionAPINamespace : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPINamespace, namespace, browser);

public:
    bool isPropertyAllowed(const ASCIILiteral& propertyName, WebPage*);
    WebExtensionAPIAction& action() LIFETIME_BOUND;
    WebExtensionAPIAlarms& alarms() LIFETIME_BOUND;
    WebExtensionAPICommands& commands() LIFETIME_BOUND;
    WebExtensionAPIAction& browserAction() { return action(); }
#if USE(SUMMIT_EXTENSIONS)
    // An object of its own (WebExtensionAPIAction::setIsPageAction).
    WebExtensionAPIAction& pageAction() LIFETIME_BOUND;
    // Null until the page first used it: events need no object made.
    WebExtensionAPIAction* pageActionIfCreated() const { return m_pageAction.get(); }
#else
    WebExtensionAPIAction& pageAction() { return action(); }
#endif
    WebExtensionAPILocalization& i18n();
    WebExtensionAPICookies& cookies() LIFETIME_BOUND;
    WebExtensionAPIMenus& menus() LIFETIME_BOUND;
    WebExtensionAPIMenus& contextMenus() { return menus(); }
    WebExtensionAPIExtension& extension() LIFETIME_BOUND;
    WebExtensionAPIExtensionTypes& extensionTypes() LIFETIME_BOUND;
    WebExtensionAPIDeclarativeNetRequest& declarativeNetRequest() LIFETIME_BOUND;
#if PLATFORM(COCOA)
#if ENABLE(INSPECTOR_EXTENSIONS)
    WebExtensionAPIDevTools& devtools() LIFETIME_BOUND;
#endif
    WebExtensionAPIDOM& dom() LIFETIME_BOUND;
    WebExtensionAPINotifications& notifications() LIFETIME_BOUND;
#endif
#if ENABLE(WK_WEB_EXTENSIONS_OFFSCREEN)
    WebExtensionAPIOffscreen& offscreen() LIFETIME_BOUND;
#endif
    WebExtensionAPIPermissions& permissions() LIFETIME_BOUND;
#if USE(SUMMIT_EXTENSIONS)
    WebExtensionAPIDevToolsHaiku& devtoolsHaiku();
    // Null until the page first used devtools: its events need no object made.
    WebExtensionAPIDevToolsHaiku* devtoolsHaikuIfCreated() const { return m_devtoolsHaiku.get(); }
    WebExtensionAPIDownloads& downloads();
    WebExtensionAPIFind& find();
    WebExtensionAPIIdle& idle();
    WebExtensionAPIManagement& management();
    WebExtensionAPINotificationsHaiku& notificationsHaiku();
    WebExtensionAPIPrivacy& privacy();
    WebExtensionAPIProxy& proxy();
    WebExtensionAPIUserScripts& userScripts();
    WebExtensionAPIContentScriptsHaiku& contentScriptsHaiku();
    WebExtensionAPIHistory& history();
    WebExtensionAPIBookmarksHaiku& bookmarks();
    WebExtensionAPISearch& search();
    WebExtensionAPIBrowsingData& browsingData();
    WebExtensionAPISessions& sessions();
    WebExtensionAPIContextualIdentities& contextualIdentities();
    WebExtensionAPITabGroups& tabGroups();
    WebExtensionAPISidebarActionHaiku& sidebarAction();
    WebExtensionAPISidebarActionHaiku& sidePanel();
    WebExtensionAPIDebuggerHaiku& debuggerHaiku();
    WebExtensionAPIDOMHaiku& domHaiku();
    WebExtensionAPIIdentity& identity();
    WebExtensionAPIClipboardHaiku& clipboardHaiku();
    WebExtensionAPIEvents& events();
    WebExtensionAPITypes& types();
    WebExtensionAPIOmnibox& omnibox();
    WebExtensionAPITheme& theme();
    // Summit #393-#395.
    WebExtensionAPITts& tts();
    WebExtensionAPIDeclarativeContent& declarativeContent();
    WebExtensionAPITopSites& topSites();
    WebExtensionAPIPublicSuffix& publicSuffix();
    WebExtensionAPIReadingList& readingList();
    WebExtensionAPIPower& power();
    WebExtensionAPISystem& system();
    WebExtensionAPIFontSettings& fontSettings();
    WebExtensionAPIPageCapture& pageCapture();
    WebExtensionAPIDns& dns();
    WebExtensionAPIBrowserSettings& browserSettings();
    WebExtensionAPICaptivePortal& captivePortal();
    WebExtensionAPIContentSettings& contentSettings();
    WebExtensionAPITabCapture& tabCapture();
    WebExtensionAPIDesktopCapture& desktopCapture();
    WebExtensionAPITts* ttsIfCreated() const { return m_tts.get(); }
#endif
    WebExtensionAPIRuntime& runtime() final;
    WebExtensionAPIScripting& scripting() LIFETIME_BOUND;
#if PLATFORM(COCOA)
#if ENABLE(WK_WEB_EXTENSIONS_SIDEBAR)
    WebExtensionAPISidePanel& sidePanel() LIFETIME_BOUND;
    WebExtensionAPISidebarAction& sidebarAction() LIFETIME_BOUND;
#endif
#if ENABLE(WK_WEB_EXTENSIONS_BOOKMARKS)
    WebExtensionAPIBookmarks& bookmarks() LIFETIME_BOUND;
#endif
#endif
    WebExtensionAPITabs& tabs() LIFETIME_BOUND;
    WebExtensionAPIStorage& storage() LIFETIME_BOUND;
    WebExtensionAPITest& test() LIFETIME_BOUND;
    WebExtensionAPIWebRequest& webRequest() LIFETIME_BOUND;
    WebExtensionAPIWebNavigation& webNavigation() LIFETIME_BOUND;
    WebExtensionAPIWindows& windows() LIFETIME_BOUND;

private:
    const RefPtr<WebExtensionAPIAction> m_action;
    const RefPtr<WebExtensionAPIAlarms> m_alarms;
    const RefPtr<WebExtensionAPICommands> m_commands;
    const RefPtr<WebExtensionAPICookies> m_cookies;
    const RefPtr<WebExtensionAPIDeclarativeNetRequest> m_declarativeNetRequest;
#if ENABLE(INSPECTOR_EXTENSIONS)
    const RefPtr<WebExtensionAPIDevTools> m_devtools;
#endif
    const RefPtr<WebExtensionAPIDOM> m_dom;
    const RefPtr<WebExtensionAPIExtension> m_extension;
    const RefPtr<WebExtensionAPIExtensionTypes> m_extensionTypes;
    const RefPtr<WebExtensionAPILocalization> m_i18n;
    const RefPtr<WebExtensionAPIMenus> m_menus;
    const RefPtr<WebExtensionAPINotifications> m_notifications;
#if ENABLE(WK_WEB_EXTENSIONS_OFFSCREEN)
    const RefPtr<WebExtensionAPIOffscreen> m_offscreen;
#endif
    RefPtr<WebExtensionAPIPermissions> m_permissions;
#if USE(SUMMIT_EXTENSIONS)
    RefPtr<WebExtensionAPIDevToolsHaiku> m_devtoolsHaiku;
    RefPtr<WebExtensionAPIDownloads> m_downloads;
    RefPtr<WebExtensionAPIFind> m_find;
    RefPtr<WebExtensionAPIIdle> m_idle;
    RefPtr<WebExtensionAPIManagement> m_management;
    RefPtr<WebExtensionAPINotificationsHaiku> m_notificationsHaiku;
    RefPtr<WebExtensionAPIPrivacy> m_privacy;
    RefPtr<WebExtensionAPIProxy> m_proxy;
    RefPtr<WebExtensionAPIUserScripts> m_userScripts;
    RefPtr<WebExtensionAPIContentScriptsHaiku> m_contentScriptsHaiku;
    RefPtr<WebExtensionAPIHistory> m_history;
    RefPtr<WebExtensionAPIBookmarksHaiku> m_bookmarksHaiku;
    RefPtr<WebExtensionAPISearch> m_search;
    RefPtr<WebExtensionAPIBrowsingData> m_browsingData;
    RefPtr<WebExtensionAPISessions> m_sessions;
    RefPtr<WebExtensionAPIContextualIdentities> m_contextualIdentities;
    RefPtr<WebExtensionAPITabGroups> m_tabGroups;
    RefPtr<WebExtensionAPISidebarActionHaiku> m_sidebarActionHaiku;
    RefPtr<WebExtensionAPISidebarActionHaiku> m_sidePanelHaiku;
    RefPtr<WebExtensionAPIDebuggerHaiku> m_debuggerHaiku;
    RefPtr<WebExtensionAPIDOMHaiku> m_domHaiku;
    RefPtr<WebExtensionAPIIdentity> m_identity;
    RefPtr<WebExtensionAPIClipboardHaiku> m_clipboardHaiku;
    RefPtr<WebExtensionAPIEvents> m_events;
    RefPtr<WebExtensionAPITypes> m_types;
    RefPtr<WebExtensionAPIAction> m_pageAction;
    RefPtr<WebExtensionAPIOmnibox> m_omnibox;
    RefPtr<WebExtensionAPITheme> m_theme;
    RefPtr<WebExtensionAPITts> m_tts;
    RefPtr<WebExtensionAPIDeclarativeContent> m_declarativeContent;
    RefPtr<WebExtensionAPITopSites> m_topSites;
    RefPtr<WebExtensionAPIPublicSuffix> m_publicSuffix;
    RefPtr<WebExtensionAPIReadingList> m_readingList;
    RefPtr<WebExtensionAPIPower> m_power;
    RefPtr<WebExtensionAPISystem> m_system;
    RefPtr<WebExtensionAPIFontSettings> m_fontSettings;
    RefPtr<WebExtensionAPIPageCapture> m_pageCapture;
    RefPtr<WebExtensionAPIDns> m_dns;
    RefPtr<WebExtensionAPIBrowserSettings> m_browserSettings;
    RefPtr<WebExtensionAPICaptivePortal> m_captivePortal;
    RefPtr<WebExtensionAPIContentSettings> m_contentSettings;
    RefPtr<WebExtensionAPITabCapture> m_tabCapture;
    RefPtr<WebExtensionAPIDesktopCapture> m_desktopCapture;
#endif
    mutable RefPtr<WebExtensionAPIRuntime> m_runtime;
    const RefPtr<WebExtensionAPIScripting> m_scripting;
#if ENABLE(WK_WEB_EXTENSIONS_SIDEBAR)
    const RefPtr<WebExtensionAPISidePanel> m_sidePanel;
    const RefPtr<WebExtensionAPISidebarAction> m_sidebarAction;
#endif
#if ENABLE(WK_WEB_EXTENSIONS_BOOKMARKS)
    const RefPtr<WebExtensionAPIBookmarks> m_bookmarks;
#endif
    const RefPtr<WebExtensionAPIStorage> m_storage;
    const RefPtr<WebExtensionAPITabs> m_tabs;
    const RefPtr<WebExtensionAPITest> m_test;
    const RefPtr<WebExtensionAPIWindows> m_windows;
    const RefPtr<WebExtensionAPIWebNavigation> m_webNavigation;
    const RefPtr<WebExtensionAPIWebRequest> m_webRequest;

#if USE(APPLE_INTERNAL_SDK) && __has_include(<WebKitAdditions/WebExtensionAPINamespaceAdditions.h>)
#include <WebKitAdditions/WebExtensionAPINamespaceAdditions.h>
#endif
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPINamespace, namespace);

#endif // ENABLE(WK_WEB_EXTENSIONS)
