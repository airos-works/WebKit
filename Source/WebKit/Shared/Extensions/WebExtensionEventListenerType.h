/*
 * Copyright (C) 2022-2024 Apple Inc. All rights reserved.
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

#include "WebExtensionContentWorldType.h"

namespace WebKit {

// If you are adding a new event, you will also need to increase 'currentBackgroundContentListenerStateVersion'
// so that your new event gets fired to non-persistent background content.
enum class WebExtensionEventListenerType : uint8_t {
    Unknown = 0,
    ActionOnClicked,
    AlarmsOnAlarm,
    CommandsOnChanged,
    CommandsOnCommand,
    CookiesOnChanged,
#if ENABLE(DNR_ON_RULE_MATCHED_DEBUG)
    DeclarativeNetRequestOnRuleMatchedDebug,
#endif
    DevToolsElementsPanelOnSelectionChanged,
    DevToolsExtensionPanelOnHidden,
    DevToolsExtensionPanelOnSearch,
    DevToolsExtensionPanelOnShown,
    DevToolsExtensionSidebarPaneOnHidden,
    DevToolsExtensionSidebarPaneOnShown,
    DevToolsInspectedWindowOnResourceAdded,
    DevToolsNetworkOnNavigated,
    DevToolsNetworkOnRequestFinished,
    DevToolsPanelsOnThemeChanged,
    DownloadsOnChanged,
    DownloadsOnCreated,
    MenusOnClicked,
    NotificationsOnButtonClicked,
    NotificationsOnClicked,
    NotificationsOnClosed,
    PermissionsOnAdded,
    PermissionsOnRemoved,
    PortOnDisconnect,
    PortOnMessage,
    RuntimeOnConnect,
    RuntimeOnConnectExternal,
    RuntimeOnInstalled,
    RuntimeOnMessage,
    RuntimeOnMessageExternal,
    RuntimeOnStartup,
    StorageOnChanged,
    TabsOnActivated,
    TabsOnAttached,
    TabsOnCreated,
    TabsOnDetached,
    TabsOnHighlighted,
    TabsOnMoved,
    TabsOnRemoved,
    TabsOnReplaced,
    TabsOnUpdated,
    TestOnMessage,
    TestOnTestStarted,
    TestOnTestFinished,
    WebNavigationOnBeforeNavigate,
    WebNavigationOnCommitted,
    WebNavigationOnCompleted,
    WebNavigationOnDOMContentLoaded,
    WebNavigationOnErrorOccurred,
    WebRequestOnAuthRequired,
    WebRequestOnBeforeRedirect,
    WebRequestOnBeforeRequest,
    WebRequestOnBeforeSendHeaders,
    WebRequestOnCompleted,
    WebRequestOnErrorOccurred,
    WebRequestOnHeadersReceived,
    WebRequestOnResponseStarted,
    WebRequestOnSendHeaders,
    WindowsOnCreated,
    WindowsOnFocusChanged,
    WindowsOnRemoved,
#if USE(SUMMIT_EXTENSIONS)
    PrivacyOnChange,
    IdleOnStateChanged,
    ManagementOnDisabled,
    ManagementOnEnabled,
    ManagementOnInstalled,
    ManagementOnUninstalled,
    NotificationsOnShown,
    RuntimeOnSuspend,
    RuntimeOnSuspendCanceled,
    RuntimeOnUpdateAvailable,
    WebNavigationOnCreatedNavigationTarget,
    WebNavigationOnHistoryStateUpdated,
    WebNavigationOnReferenceFragmentUpdated,
    WebNavigationOnTabReplaced,
    DownloadsOnErased,
    TabsOnZoomChange,
    WindowsOnBoundsChanged,
    HistoryOnVisited,
    HistoryOnVisitRemoved,
    BookmarksOnCreated,
    BookmarksOnRemoved,
    BookmarksOnChanged,
    BookmarksOnMoved,
    SessionsOnChanged,
    MenusOnShown,
    MenusOnHidden,
    TabGroupsOnCreated,
    TabGroupsOnUpdated,
    TabGroupsOnRemoved,
    TabGroupsOnMoved,
    // declarativeNetRequest.onRuleMatchedDebug without Cocoa's
    // DNR_ON_RULE_MATCHED_DEBUG (whose value sits mid-enum).
    DeclarativeNetRequestOnRuleMatchedDebugHaiku,
    ContextualIdentitiesOnCreated,
    ContextualIdentitiesOnUpdated,
    ContextualIdentitiesOnRemoved,
    // chrome.debugger.onEvent and onDetach (WebExtensionContextAPIDebuggerHaiku.cpp).
    DebuggerOnEventHaiku,
    DebuggerOnDetachHaiku,
    ProxyOnErrorHaiku,
    DownloadsOnDeterminingFilename,
    BookmarksOnChildrenReordered,
    BookmarksOnImportBegan,
    BookmarksOnImportEnded,
    HistoryOnTitleChanged,
    IdentityOnSignInChanged,
    // Summit's extension UI (WebExtensionContextUIHaiku.cpp).
    ActionOnUserSettingsChangedHaiku,
    PageActionOnClickedHaiku,
    OmniboxOnInputStartedHaiku,
    OmniboxOnInputChangedHaiku,
    OmniboxOnInputEnteredHaiku,
    OmniboxOnInputCancelledHaiku,
    OmniboxOnDeleteSuggestionHaiku,
    ThemeOnUpdatedHaiku,
    SidePanelOnOpenedHaiku,
    SidePanelOnClosedHaiku,
    NotificationsOnPermissionLevelChangedHaiku,
    NotificationsOnShowSettingsHaiku,
    // The namespaces of #393-#395 (WebExtensionContextAPINamespacesHaiku.cpp).
    // TtsOnUtteranceEventHaiku carries a tts.speak() call's onEvent events to
    // the page that spoke; NeverFiresHaiku is the type of the events of
    // namespaces that exist so that code using them runs, but never fire.
    TtsOnVoicesChangedHaiku,
    TtsOnUtteranceEventHaiku,
    ReadingListOnEntryAddedHaiku,
    ReadingListOnEntryRemovedHaiku,
    ReadingListOnEntryUpdatedHaiku,
    FontSettingsOnFontChangedHaiku,
    FontSettingsOnDefaultFontSizeChangedHaiku,
    FontSettingsOnDefaultFixedFontSizeChangedHaiku,
    FontSettingsOnMinimumFontSizeChangedHaiku,
    SystemDisplayOnDisplayChangedHaiku,
    SystemStorageOnAttachedHaiku,
    SystemStorageOnDetachedHaiku,
    BrowserSettingOnChangeHaiku,
    CaptivePortalOnStateChangedHaiku,
    CaptivePortalOnConnectivityAvailableHaiku,
    TabCaptureOnStatusChangedHaiku,
    NeverFiresHaiku,
#endif
};

inline String toAPIString(WebExtensionEventListenerType eventType)
{
    switch (eventType) {
#if USE(SUMMIT_EXTENSIONS)
    case WebExtensionEventListenerType::PrivacyOnChange:
        return "onChange"_s;
    case WebExtensionEventListenerType::IdleOnStateChanged:
        return "onStateChanged"_s;
    case WebExtensionEventListenerType::ManagementOnDisabled:
        return "onDisabled"_s;
    case WebExtensionEventListenerType::ManagementOnEnabled:
        return "onEnabled"_s;
    case WebExtensionEventListenerType::ManagementOnInstalled:
        return "onInstalled"_s;
    case WebExtensionEventListenerType::ManagementOnUninstalled:
        return "onUninstalled"_s;
    case WebExtensionEventListenerType::NotificationsOnShown:
        return "onShown"_s;
    case WebExtensionEventListenerType::RuntimeOnSuspend:
        return "onSuspend"_s;
    case WebExtensionEventListenerType::RuntimeOnSuspendCanceled:
        return "onSuspendCanceled"_s;
    case WebExtensionEventListenerType::RuntimeOnUpdateAvailable:
        return "onUpdateAvailable"_s;
    case WebExtensionEventListenerType::WebNavigationOnCreatedNavigationTarget:
        return "onCreatedNavigationTarget"_s;
    case WebExtensionEventListenerType::WebNavigationOnHistoryStateUpdated:
        return "onHistoryStateUpdated"_s;
    case WebExtensionEventListenerType::WebNavigationOnReferenceFragmentUpdated:
        return "onReferenceFragmentUpdated"_s;
    case WebExtensionEventListenerType::WebNavigationOnTabReplaced:
        return "onTabReplaced"_s;
    case WebExtensionEventListenerType::DownloadsOnErased:
        return "onErased"_s;
    case WebExtensionEventListenerType::TabsOnZoomChange:
        return "onZoomChange"_s;
    case WebExtensionEventListenerType::WindowsOnBoundsChanged:
        return "onBoundsChanged"_s;
    case WebExtensionEventListenerType::HistoryOnVisited:
        return "onVisited"_s;
    case WebExtensionEventListenerType::HistoryOnVisitRemoved:
        return "onVisitRemoved"_s;
    case WebExtensionEventListenerType::BookmarksOnCreated:
        return "onCreated"_s;
    case WebExtensionEventListenerType::BookmarksOnRemoved:
        return "onRemoved"_s;
    case WebExtensionEventListenerType::BookmarksOnChanged:
        return "onChanged"_s;
    case WebExtensionEventListenerType::BookmarksOnMoved:
        return "onMoved"_s;
    case WebExtensionEventListenerType::SessionsOnChanged:
        return "onChanged"_s;
    case WebExtensionEventListenerType::MenusOnShown:
        return "onShown"_s;
    case WebExtensionEventListenerType::MenusOnHidden:
        return "onHidden"_s;
    case WebExtensionEventListenerType::TabGroupsOnCreated:
        return "onCreated"_s;
    case WebExtensionEventListenerType::TabGroupsOnUpdated:
        return "onUpdated"_s;
    case WebExtensionEventListenerType::TabGroupsOnRemoved:
        return "onRemoved"_s;
    case WebExtensionEventListenerType::TabGroupsOnMoved:
        return "onMoved"_s;
    case WebExtensionEventListenerType::DeclarativeNetRequestOnRuleMatchedDebugHaiku:
        return "onRuleMatchedDebug"_s;
    case WebExtensionEventListenerType::ContextualIdentitiesOnCreated:
        return "onCreated"_s;
    case WebExtensionEventListenerType::ContextualIdentitiesOnUpdated:
        return "onUpdated"_s;
    case WebExtensionEventListenerType::ContextualIdentitiesOnRemoved:
        return "onRemoved"_s;
    case WebExtensionEventListenerType::DebuggerOnEventHaiku:
        return "onEvent"_s;
    case WebExtensionEventListenerType::DebuggerOnDetachHaiku:
        return "onDetach"_s;
    case WebExtensionEventListenerType::ProxyOnErrorHaiku:
        return "onProxyError"_s;
    case WebExtensionEventListenerType::DownloadsOnDeterminingFilename:
        return "onDeterminingFilename"_s;
    case WebExtensionEventListenerType::BookmarksOnChildrenReordered:
        return "onChildrenReordered"_s;
    case WebExtensionEventListenerType::BookmarksOnImportBegan:
        return "onImportBegan"_s;
    case WebExtensionEventListenerType::BookmarksOnImportEnded:
        return "onImportEnded"_s;
    case WebExtensionEventListenerType::HistoryOnTitleChanged:
        return "onTitleChanged"_s;
    case WebExtensionEventListenerType::IdentityOnSignInChanged:
        return "onSignInChanged"_s;
    case WebExtensionEventListenerType::ActionOnUserSettingsChangedHaiku:
        return "onUserSettingsChanged"_s;
    case WebExtensionEventListenerType::PageActionOnClickedHaiku:
        return "onClicked"_s;
    case WebExtensionEventListenerType::OmniboxOnInputStartedHaiku:
        return "onInputStarted"_s;
    case WebExtensionEventListenerType::OmniboxOnInputChangedHaiku:
        return "onInputChanged"_s;
    case WebExtensionEventListenerType::OmniboxOnInputEnteredHaiku:
        return "onInputEntered"_s;
    case WebExtensionEventListenerType::OmniboxOnInputCancelledHaiku:
        return "onInputCancelled"_s;
    case WebExtensionEventListenerType::OmniboxOnDeleteSuggestionHaiku:
        return "onDeleteSuggestion"_s;
    case WebExtensionEventListenerType::ThemeOnUpdatedHaiku:
        return "onUpdated"_s;
    case WebExtensionEventListenerType::SidePanelOnOpenedHaiku:
        return "onOpened"_s;
    case WebExtensionEventListenerType::SidePanelOnClosedHaiku:
        return "onClosed"_s;
    case WebExtensionEventListenerType::NotificationsOnPermissionLevelChangedHaiku:
        return "onPermissionLevelChanged"_s;
    case WebExtensionEventListenerType::NotificationsOnShowSettingsHaiku:
        return "onShowSettings"_s;
    case WebExtensionEventListenerType::TtsOnVoicesChangedHaiku:
        return "onVoicesChanged"_s;
    case WebExtensionEventListenerType::TtsOnUtteranceEventHaiku:
        return "onEvent"_s;
    case WebExtensionEventListenerType::ReadingListOnEntryAddedHaiku:
        return "onEntryAdded"_s;
    case WebExtensionEventListenerType::ReadingListOnEntryRemovedHaiku:
        return "onEntryRemoved"_s;
    case WebExtensionEventListenerType::ReadingListOnEntryUpdatedHaiku:
        return "onEntryUpdated"_s;
    case WebExtensionEventListenerType::FontSettingsOnFontChangedHaiku:
        return "onFontChanged"_s;
    case WebExtensionEventListenerType::FontSettingsOnDefaultFontSizeChangedHaiku:
        return "onDefaultFontSizeChanged"_s;
    case WebExtensionEventListenerType::FontSettingsOnDefaultFixedFontSizeChangedHaiku:
        return "onDefaultFixedFontSizeChanged"_s;
    case WebExtensionEventListenerType::FontSettingsOnMinimumFontSizeChangedHaiku:
        return "onMinimumFontSizeChanged"_s;
    case WebExtensionEventListenerType::SystemDisplayOnDisplayChangedHaiku:
        return "onDisplayChanged"_s;
    case WebExtensionEventListenerType::SystemStorageOnAttachedHaiku:
        return "onAttached"_s;
    case WebExtensionEventListenerType::SystemStorageOnDetachedHaiku:
        return "onDetached"_s;
    case WebExtensionEventListenerType::BrowserSettingOnChangeHaiku:
        return "onChange"_s;
    case WebExtensionEventListenerType::CaptivePortalOnStateChangedHaiku:
        return "onStateChanged"_s;
    case WebExtensionEventListenerType::CaptivePortalOnConnectivityAvailableHaiku:
        return "onConnectivityAvailable"_s;
    case WebExtensionEventListenerType::TabCaptureOnStatusChangedHaiku:
        return "onStatusChanged"_s;
    case WebExtensionEventListenerType::NeverFiresHaiku:
        return "onEvent"_s;
#endif
    case WebExtensionEventListenerType::Unknown:
        return nullString();
    case WebExtensionEventListenerType::ActionOnClicked:
        return "onClicked"_s;
    case WebExtensionEventListenerType::AlarmsOnAlarm:
        return "onAlarm"_s;
    case WebExtensionEventListenerType::CommandsOnChanged:
        return "onChanged"_s;
    case WebExtensionEventListenerType::CommandsOnCommand:
        return "onCommand"_s;
    case WebExtensionEventListenerType::CookiesOnChanged:
        return "onChanged"_s;
#if ENABLE(DNR_ON_RULE_MATCHED_DEBUG)
    case WebExtensionEventListenerType::DeclarativeNetRequestOnRuleMatchedDebug:
        return "onRuleMatchedDebug"_s;
#endif
    case WebExtensionEventListenerType::DevToolsElementsPanelOnSelectionChanged:
        return "onSelectionChanged"_s;
    case WebExtensionEventListenerType::DevToolsExtensionPanelOnHidden:
        return "onHidden"_s;
    case WebExtensionEventListenerType::DevToolsExtensionPanelOnSearch:
        return "onSearch"_s;
    case WebExtensionEventListenerType::DevToolsExtensionPanelOnShown:
        return "onShown"_s;
    case WebExtensionEventListenerType::DevToolsExtensionSidebarPaneOnHidden:
        return "onHidden"_s;
    case WebExtensionEventListenerType::DevToolsExtensionSidebarPaneOnShown:
        return "onShown"_s;
    case WebExtensionEventListenerType::DevToolsInspectedWindowOnResourceAdded:
        return "onResourceAdded"_s;
    case WebExtensionEventListenerType::DevToolsNetworkOnNavigated:
        return "onNavigated"_s;
    case WebExtensionEventListenerType::DevToolsNetworkOnRequestFinished:
        return "onRequestFinished"_s;
    case WebExtensionEventListenerType::DevToolsPanelsOnThemeChanged:
        return "onThemeChanged"_s;
    case WebExtensionEventListenerType::DownloadsOnChanged:
        return "onChanged"_s;
    case WebExtensionEventListenerType::DownloadsOnCreated:
        return "onCreated"_s;
    case WebExtensionEventListenerType::MenusOnClicked:
        return "onClicked"_s;
    case WebExtensionEventListenerType::NotificationsOnButtonClicked:
        return "onButtonClicked"_s;
    case WebExtensionEventListenerType::NotificationsOnClicked:
        return "onClicked"_s;
    case WebExtensionEventListenerType::NotificationsOnClosed:
        return "onClosed"_s;
    case WebExtensionEventListenerType::PermissionsOnAdded:
        return "onAdded"_s;
    case WebExtensionEventListenerType::PermissionsOnRemoved:
        return "onRemoved"_s;
    case WebExtensionEventListenerType::PortOnDisconnect:
        return "onDisconnect"_s;
    case WebExtensionEventListenerType::PortOnMessage:
        return "onMessage"_s;
    case WebExtensionEventListenerType::RuntimeOnConnect:
        return "onConnect"_s;
    case WebExtensionEventListenerType::RuntimeOnConnectExternal:
        return "onConnectExternal"_s;
    case WebExtensionEventListenerType::RuntimeOnInstalled:
        return "onInstalled"_s;
    case WebExtensionEventListenerType::RuntimeOnMessage:
        return "onMessage"_s;
    case WebExtensionEventListenerType::RuntimeOnMessageExternal:
        return "onMessageExternal"_s;
    case WebExtensionEventListenerType::RuntimeOnStartup:
        return "onStartup"_s;
    case WebExtensionEventListenerType::StorageOnChanged:
        return "onChanged"_s;
    case WebExtensionEventListenerType::TabsOnActivated:
        return "onActivated"_s;
    case WebExtensionEventListenerType::TabsOnAttached:
        return "onAttached"_s;
    case WebExtensionEventListenerType::TabsOnCreated:
        return "onCreated"_s;
    case WebExtensionEventListenerType::TabsOnDetached:
        return "onDetached"_s;
    case WebExtensionEventListenerType::TabsOnHighlighted:
        return "onHighlighted"_s;
    case WebExtensionEventListenerType::TabsOnMoved:
        return "onMoved"_s;
    case WebExtensionEventListenerType::TabsOnRemoved:
        return "onRemoved"_s;
    case WebExtensionEventListenerType::TabsOnReplaced:
        return "onReplaced"_s;
    case WebExtensionEventListenerType::TabsOnUpdated:
        return "onUpdated"_s;
    case WebExtensionEventListenerType::TestOnMessage:
        return "onMessage"_s;
    case WebExtensionEventListenerType::TestOnTestStarted:
        return "onTestStarted"_s;
    case WebExtensionEventListenerType::TestOnTestFinished:
        return "onTestFinished"_s;
    case WebExtensionEventListenerType::WebNavigationOnBeforeNavigate:
        return "onBeforeNavigate"_s;
    case WebExtensionEventListenerType::WebNavigationOnCommitted:
        return "onCommitted"_s;
    case WebExtensionEventListenerType::WebNavigationOnCompleted:
        return "onCompleted"_s;
    case WebExtensionEventListenerType::WebNavigationOnDOMContentLoaded:
        return "onDOMContentLoaded"_s;
    case WebExtensionEventListenerType::WebNavigationOnErrorOccurred:
        return "onErrorOccurred"_s;
    case WebExtensionEventListenerType::WebRequestOnAuthRequired:
        return "onAuthRequired"_s;
    case WebExtensionEventListenerType::WebRequestOnBeforeRedirect:
        return "onBeforeRedirect"_s;
    case WebExtensionEventListenerType::WebRequestOnBeforeRequest:
        return "onBeforeRequest"_s;
    case WebExtensionEventListenerType::WebRequestOnBeforeSendHeaders:
        return "onBeforeSendHeaders"_s;
    case WebExtensionEventListenerType::WebRequestOnCompleted:
        return "onCompleted"_s;
    case WebExtensionEventListenerType::WebRequestOnErrorOccurred:
        return "onErrorOccurred"_s;
    case WebExtensionEventListenerType::WebRequestOnHeadersReceived:
        return "onHeadersReceived"_s;
    case WebExtensionEventListenerType::WebRequestOnResponseStarted:
        return "onResponseStarted"_s;
    case WebExtensionEventListenerType::WebRequestOnSendHeaders:
        return "onSendHeaders"_s;
    case WebExtensionEventListenerType::WindowsOnCreated:
        return "onCreated"_s;
    case WebExtensionEventListenerType::WindowsOnFocusChanged:
        return "onFocusChanged"_s;
    case WebExtensionEventListenerType::WindowsOnRemoved:
        return "onRemoved"_s;
    }

    ASSERT_NOT_REACHED();
    return emptyString();
}

using WebExtensionEventListenerTypeWorldPair = std::pair<WebExtensionEventListenerType, WebExtensionContentWorldType>;

} // namespace WebKit

namespace WTF {

template<> struct DefaultHash<WebKit::WebExtensionEventListenerType> : IntHash<WebKit::WebExtensionEventListenerType> { };
template<> struct HashTraits<WebKit::WebExtensionEventListenerType> : StrongEnumHashTraits<WebKit::WebExtensionEventListenerType> { };

} // namespace WTF

#endif // ENABLE(WK_WEB_EXTENSIONS)
