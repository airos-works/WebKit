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

#include "MessageReceiver.h"
#include "WebExtensionContentWorldType.h"
#include "WebExtensionContextParameters.h"
#include "WebExtensionLocalization.h"
#include "WebExtensionMessage.h"
#include "WebExtensionPortChannelIdentifier.h"
#include "WebPageProxyIdentifier.h"
#include <WebCore/DOMWrapperWorld.h>
#include <WebCore/FrameIdentifier.h>
#include <WebCore/PageIdentifier.h>
#include <wtf/Forward.h>
#include <wtf/TZoneMalloc.h>
#include <wtf/WeakHashMap.h>
#include <wtf/WeakHashSet.h>
#include <wtf/WeakPtr.h>

#if ENABLE(INSPECTOR_EXTENSIONS)
#include "InspectorExtensionTypes.h"
#endif

#if USE(SUMMIT_EXTENSIONS)
#include "WebExtensionFrameIdentifier.h"
#include <wtf/Seconds.h>
#include <wtf/UUID.h>
#endif

OBJC_CLASS JSValue;
OBJC_CLASS NSDictionary;

namespace IPC {
class FormDataReference;
}

namespace WebCore {
class AuthenticationChallenge;
class ResourceError;
class ResourceRequest;
class ResourceResponse;
struct CookieChange;
}

namespace WebKit {

class WebExtensionAPINamespace;
class WebExtensionMenuClickHandlerStore;
class WebExtensionAPIStorage;
class WebExtensionAPIWebPageNamespace;
class WebExtensionControllerProxy;
class WebExtensionMatchPattern;
class WebFrame;
class WebPage;

struct ResourceLoadInfo;
struct WebExtensionAlarmParameters;
struct WebExtensionFrameParameters;
struct WebExtensionMenuItemContextParameters;
struct WebExtensionMenuItemParameters;
struct WebExtensionMessageSenderParameters;
struct WebExtensionMessageTargetParameters;
struct WebExtensionTabParameters;
struct WebExtensionWindowParameters;

enum class WebExtensionEventListenerType : uint8_t;

class WebExtensionContextProxy final : public RefCounted<WebExtensionContextProxy>, public IPC::MessageReceiver {
    WTF_MAKE_TZONE_ALLOCATED(WebExtensionContextProxy);
    WTF_MAKE_NONCOPYABLE(WebExtensionContextProxy);

public:
    NODELETE static RefPtr<WebExtensionContextProxy> get(WebExtensionContextIdentifier);
    static Ref<WebExtensionContextProxy> getOrCreate(const WebExtensionContextParameters&, WebExtensionControllerProxy&, WebPage* = nullptr);

    ~WebExtensionContextProxy();

    void ref() const final { RefCounted::ref(); }
    void deref() const final { RefCounted::deref(); }

    using WeakFrameSet = WeakHashSet<WebFrame>;
    using TabWindowIdentifierPair = std::pair<std::optional<WebExtensionTabIdentifier>, std::optional<WebExtensionWindowIdentifier>>;
    using WeakPageTabWindowMap = WeakHashMap<WebPage, TabWindowIdentifierPair>;
    using PermissionsMap = WebExtensionPermissionsMap;

    WebExtensionContextIdentifier identifier() const { return m_privilegedIdentifier ? *m_privilegedIdentifier : m_unprivilegedIdentifier; }
    WebExtensionContextIdentifier unprivilegedIdentifier() const { return m_unprivilegedIdentifier; }
    Markable<WebExtensionContextIdentifier> privilegedIdentifier() const { return m_privilegedIdentifier; }

    NODELETE WebExtensionControllerProxy* extensionControllerProxy() const;

    bool operator==(const WebExtensionContextProxy& other) const { return (this == &other); }

    const URL& baseURL() const LIFETIME_BOUND { return m_baseURL; }
    const String& uniqueIdentifier() const LIFETIME_BOUND { return m_uniqueIdentifier; }

    bool isURLForThisExtension(const URL&) const;

    RefPtr<JSON::Object> manifest() const { return m_manifest ? protect(m_manifest)->asObject() : nullptr; }

    double manifestVersion() const { return m_manifestVersion; }
    bool supportsManifestVersion(double version) const { return manifestVersion() >= version; }
    bool usesStructuredCloneMessageSerialization() const { return m_usesStructuredCloneMessageSerialization; }
    RefPtr<WebExtensionLocalization> localization() const { return m_localization; }

    bool isStorageAllowedInUntrustedContexts(WebExtensionDataType dataType) const { return isStorageTypeAllowedInUntrustedContexts(m_storageAccessLevels, dataType); }

    PAL::SessionID defaultSessionID() const { return m_defaultSessionID; }

    NODELETE bool inTestingMode() const;

    bool hasDOMWrapperWorld(WebExtensionContentWorldType contentWorldType) const { return contentWorldType != WebExtensionContentWorldType::ContentScript || hasContentScriptWorld(); }
    Ref<WebCore::DOMWrapperWorld> toDOMWrapperWorld(WebExtensionContentWorldType) const;

    static WebCore::DOMWrapperWorld& mainWorldSingleton() { return WebCore::mainThreadNormalWorldSingleton(); }

    bool hasContentScriptWorld() const { return !!m_contentScriptWorld; }
#if USE(SUMMIT_EXTENSIONS)
    bool matchesContentScriptWorld(const WebCore::DOMWrapperWorld&) const;
    std::optional<ContentWorldIdentifier> contentScriptWorldIdentifier() const { return m_contentScriptWorldIdentifier; }
#endif
    WebCore::DOMWrapperWorld& contentScriptWorld() const { RELEASE_ASSERT(hasContentScriptWorld()); return *m_contentScriptWorld; }
    void setContentScriptWorld(WebCore::DOMWrapperWorld&);

    void addFrameWithExtensionContent(WebFrame&);
#if USE(SUMMIT_EXTENSIONS)
    void addMenusClickHandlerStore(WebExtensionMenuClickHandlerStore&);
#endif

    void didEncounterScriptError(const String& message, const String& sourceURL, unsigned lineNumber, unsigned columnNumber, WebExtensionContentWorldType);

    NODELETE std::optional<WebExtensionTabIdentifier> tabIdentifier(WebPage&) const;

    NODELETE RefPtr<WebPage> backgroundPage() const;
    NODELETE void setBackgroundPage(WebPage&);

    bool isUnsupportedAPI(const String& propertyPath, const ASCIILiteral& propertyName) const;

    bool hasPermission(const String& permission) const;

#if ENABLE(INSPECTOR_EXTENSIONS) || USE(SUMMIT_EXTENSIONS)
    void addInspectorPage(WebPage&, std::optional<WebExtensionTabIdentifier>, std::optional<WebExtensionWindowIdentifier>);

    void addInspectorBackgroundPage(WebPage&, std::optional<WebExtensionTabIdentifier>, std::optional<WebExtensionWindowIdentifier>);
    NODELETE bool isInspectorBackgroundPage(WebPage&) const;
#endif
#if USE(SUMMIT_EXTENSIONS)
    // Summit's developer tools: the pages of the panels an extension's
    // devtools_page (an inspector background page) created, and the theme
    // of the tools inspecting a tab ("light" or "dark").
    NODELETE bool isInspectorPage(WebPage&) const;
    String devToolsThemeHaiku(WebPage&) const;
#endif

#if ENABLE(INSPECTOR_EXTENSIONS)
    Inspector::ExtensionAppearance inspectorAppearance() const { return m_inspectorAppearance; }
    void setInspectorAppearance(Inspector::ExtensionAppearance appearance) { m_inspectorAppearance = appearance; }
#endif

    Vector<Ref<WebPage>> popupPages(std::optional<WebExtensionTabIdentifier> = std::nullopt, std::optional<WebExtensionWindowIdentifier> = std::nullopt) const;
    void addPopupPage(WebPage&, std::optional<WebExtensionTabIdentifier>, std::optional<WebExtensionWindowIdentifier>);

    Vector<Ref<WebPage>> tabPages(std::optional<WebExtensionTabIdentifier> = std::nullopt, std::optional<WebExtensionWindowIdentifier> = std::nullopt) const;
    void addTabPage(WebPage&, std::optional<WebExtensionTabIdentifier>, std::optional<WebExtensionWindowIdentifier>);

#if ENABLE(WK_WEB_EXTENSIONS_OFFSCREEN)
    NODELETE void setOffscreenPage(WebPage&);
    NODELETE bool isOffscreenPage(WebPage&) const;
#endif

    void enumerateFramesAndNamespaceObjects(NOESCAPE const Function<void(WebFrame&, WebExtensionAPINamespace&)>&, Ref<WebCore::DOMWrapperWorld>&& = mainWorldSingleton());
    void enumerateFramesAndWebPageNamespaceObjects(NOESCAPE const Function<void(WebFrame&, WebExtensionAPIWebPageNamespace&)>&);

    void enumerateNamespaceObjects(NOESCAPE const Function<void(WebExtensionAPINamespace&)>& function)
    {
        enumerateFramesAndNamespaceObjects([&](auto&, auto& namespaceObject) {
            function(namespaceObject);
        });
    }

#if USE(SUMMIT_EXTENSIONS)
    // Blocking listeners that already received an event through the blocking
    // dispatch are skipped when the observation of the same load/phase arrives.
    void noteBlockingWebRequestDeliveryHaiku(uint64_t resourceLoadID, uint8_t phase);
    bool consumeBlockingWebRequestDeliveryHaiku(uint64_t resourceLoadID, uint8_t phase);
    void forgetBlockingWebRequestDeliveriesHaiku(uint64_t resourceLoadID);
    // How long this extension's blocking webRequest listeners may take: the
    // full deadline, or a short one once several in a row missed it (a stuck
    // extension, such as uBlock Origin 1.76 that failed to start, held every
    // load for the full deadline), until one answers in time again.
    Seconds blockingWebRequestListenerTimeoutHaiku() const;
    void noteBlockingWebRequestListenersSettledHaiku(bool inTime);

#endif
private:
    explicit WebExtensionContextProxy(const WebExtensionContextParameters&);

    static RefPtr<WebExtensionLocalization> parseLocalization(RefPtr<API::Data>, const URL& baseURL);

    bool isBackgroundServiceWorkerStillActivating();
    void dispatchRuntimeMessageEventOnceBackgroundServiceWorkerIsActive(WebExtensionContentWorldType, WebExtensionMessage, std::optional<WebExtensionMessageTargetParameters>, WebExtensionMessageSenderParameters, bool userGesture, CompletionHandler<void(std::optional<WebExtensionMessage>&& reply)>&&, unsigned remainingActivationPollAttempts);

    // Action
    void dispatchActionClickedEvent(const std::optional<WebExtensionTabParameters>&);

    // Alarms
    void dispatchAlarmsEvent(const WebExtensionAlarmParameters&);

    // Commands
    void dispatchCommandsCommandEvent(const String& identifier, const std::optional<WebExtensionTabParameters>&);
    void dispatchCommandsChangedEvent(const String& identifier, const String& oldShortcut, const String& newShortcut);

    // Cookies
#if USE(SUMMIT_EXTENSIONS) && USE(SUMMIT_COOKIE_CHANGES)
    void dispatchCookiesChangedEvent(PAL::SessionID, const Vector<WebCore::CookieChange>&);
#else
    void dispatchCookiesChangedEvent();
#endif

#if ENABLE(DNR_ON_RULE_MATCHED_DEBUG)
    // DeclarativeNetRequest
    void dispatchOnRuleMatchedDebugEvent(const WebCore::ContentRuleListMatchedRule&);
#endif

#if ENABLE(INSPECTOR_EXTENSIONS) || USE(SUMMIT_EXTENSIONS)
    // DevTools
    void addInspectorPageIdentifier(WebCore::PageIdentifier, std::optional<WebExtensionTabIdentifier>, std::optional<WebExtensionWindowIdentifier>);
    void addInspectorBackgroundPageIdentifier(WebCore::PageIdentifier, std::optional<WebExtensionTabIdentifier>, std::optional<WebExtensionWindowIdentifier>);
#endif
#if USE(SUMMIT_EXTENSIONS)
    void dispatchDevToolsEventHaiku(WebExtensionEventListenerType, WebExtensionTabIdentifier, uint64_t panel, const String& argumentJSON, std::optional<WebCore::FrameIdentifier>);
#endif
#if ENABLE(INSPECTOR_EXTENSIONS)
    void dispatchDevToolsExtensionPanelShownEvent(Inspector::ExtensionTabID, WebCore::FrameIdentifier);
    void dispatchDevToolsExtensionPanelHiddenEvent(Inspector::ExtensionTabID);
    void dispatchDevToolsNetworkNavigatedEvent(const URL&);
    void dispatchDevToolsPanelsThemeChangedEvent(Inspector::ExtensionAppearance);
#endif

    // Extension
    void setBackgroundPageIdentifier(WebCore::PageIdentifier);
    void addPopupPageIdentifier(WebCore::PageIdentifier, std::optional<WebExtensionTabIdentifier>, std::optional<WebExtensionWindowIdentifier>);
    void addTabPageIdentifier(WebCore::PageIdentifier, WebExtensionTabIdentifier, std::optional<WebExtensionWindowIdentifier>);

#if ENABLE(WK_WEB_EXTENSIONS_OFFSCREEN)
    // Offscreen
    void setOffscreenPageIdentifier(WebCore::PageIdentifier);
#endif

    // Menus
#if USE(SUMMIT_EXTENSIONS)
    void dispatchMenusClickedEvent(const WebExtensionMenuItemParameters&, bool wasChecked, const WebExtensionMenuItemContextParameters&, const std::optional<WebExtensionTabParameters>&, const std::optional<WTF::UUID>&);
    void removeMenusClickHandlers(const Vector<WTF::UUID>&);
    void clearMenusClickHandlerStores();
#else
    void dispatchMenusClickedEvent(const WebExtensionMenuItemParameters&, bool wasChecked, const WebExtensionMenuItemContextParameters&, const std::optional<WebExtensionTabParameters>&);
#endif

#if USE(SUMMIT_EXTENSIONS)
    void dispatchPrivacyChanged(const String& setting, const String& detailsJSON);
#endif

#if USE(SUMMIT_EXTENSIONS)
    // Downloads
    void dispatchDownloadsEvent(WebExtensionEventListenerType, const String& argumentJSON);
    // Notifications: a click on one (onClicked) or a choice of its buttons
    // (onButtonClicked).
    void dispatchNotificationsEventHaiku(WebExtensionEventListenerType, const String& identifier, uint64_t buttonIndex);
#endif

#if ENABLE(WK_WEB_EXTENSIONS_NOTIFICATIONS)
    // Notifications
    void dispatchNotificationsClickedEvent(const String& identifier);
    void dispatchNotificationsButtonClickedEvent(const String& identifier, uint64_t buttonIndex);
    void dispatchNotificationsClosedEvent(const String& identifier, bool byUser);
#endif

    // Permissions
    void updateGrantedPermissions(PermissionsMap&&);
    void dispatchPermissionsEvent(WebExtensionEventListenerType, HashSet<String> permissions, HashSet<String> origins);

    // Port
    void dispatchPortMessageEvent(WebExtensionContentWorldType sourceContentWorldType, WebExtensionContentWorldType targetContentWorldType, std::optional<WebPageProxyIdentifier>, WebExtensionPortChannelIdentifier, const WebExtensionMessage&, bool userGesture);
#if USE(SUMMIT_EXTENSIONS)
    void dispatchPortDisconnectEvent(WebExtensionPortChannelIdentifier, const std::optional<String>& errorMessage);
#else
    void dispatchPortDisconnectEvent(WebExtensionPortChannelIdentifier);
#endif

    // Runtime
#if USE(SUMMIT_EXTENSIONS)
    // hadListener: set when a listener got the message (tabs messages).
    void internalDispatchRuntimeMessageEvent(WebExtensionContentWorldType, const WebExtensionMessage&, const std::optional<WebExtensionMessageTargetParameters>&, const WebExtensionMessageSenderParameters&, bool userGesture, CompletionHandler<void(std::optional<WebExtensionMessage>&& reply)>&&, bool* hadListener = nullptr);
#else
    void internalDispatchRuntimeMessageEvent(WebExtensionContentWorldType, const WebExtensionMessage&, const std::optional<WebExtensionMessageTargetParameters>&, const WebExtensionMessageSenderParameters&, bool userGesture, CompletionHandler<void(std::optional<WebExtensionMessage>&& reply)>&&);
#endif
    void internalDispatchRuntimeConnectEvent(WebExtensionContentWorldType, WebExtensionPortChannelIdentifier, const String& name, const std::optional<WebExtensionMessageTargetParameters>&, const WebExtensionMessageSenderParameters&, bool userGesture, CompletionHandler<void(HashCountedSet<WebPageProxyIdentifier>&&)>&&);
    void dispatchRuntimeMessageEvent(WebExtensionContentWorldType, const WebExtensionMessage&, const std::optional<WebExtensionMessageTargetParameters>&, const WebExtensionMessageSenderParameters&, bool userGesture, CompletionHandler<void(std::optional<WebExtensionMessage>&& reply)>&&);
    void dispatchRuntimeConnectEvent(WebExtensionContentWorldType, WebExtensionPortChannelIdentifier, const String& name, const std::optional<WebExtensionMessageTargetParameters>&, const WebExtensionMessageSenderParameters&, bool userGesture, CompletionHandler<void(HashCountedSet<WebPageProxyIdentifier>&&)>&&);
    void dispatchRuntimeInstalledEvent(WebExtensionContextInstallReason, const String& previousVersion);
    void dispatchRuntimeStartupEvent();
    bool matchesTarget(WebFrame&, const std::optional<WebExtensionMessageTargetParameters>&);

    // Storage
    void setStorageAccessLevel(WebExtensionDataType, WebExtensionStorageAccessLevel);
    void dispatchStorageChangedEvent(const Vector<String>& onChangedJSON, WebExtensionDataType, WebExtensionContentWorldType);

    // Tabs
#if USE(SUMMIT_EXTENSIONS)
    void dispatchTabsMessageEvent(WebExtensionContentWorldType, const WebExtensionMessage&, const WebExtensionMessageTargetParameters&, const WebExtensionMessageSenderParameters&, bool userGesture, CompletionHandler<void(std::optional<WebExtensionMessage>&& reply, bool hadListener)>&&);
#endif
    void dispatchTabsCreatedEvent(const WebExtensionTabParameters&);
    void dispatchTabsUpdatedEvent(const WebExtensionTabParameters&, const WebExtensionTabParameters& changedParameters);
#if USE(SUMMIT_EXTENSIONS)
    void dispatchTabsZoomChangeEventHaiku(WebExtensionTabIdentifier, double oldZoomFactor, double newZoomFactor);
    void dispatchHistoryEventHaiku(WebExtensionEventListenerType, const String& json);
    void dispatchIdleStateChangedHaiku(const String& state);
    void dispatchRuntimeSuspendEventHaiku(WebExtensionEventListenerType, CompletionHandler<void()>&&);
    void dispatchDownloadsDeterminingFilenameHaiku(const String& itemJSON, CompletionHandler<void(String&&)>&&);
    void dispatchActionClickedEventHaiku(bool pageAction, const std::optional<WebExtensionTabParameters>&, const String& clickDataJSON);
    void setMenuTargetElementHaiku(WebCore::PageIdentifier, uint64_t targetElementIdentifier);
    void dispatchBookmarksEventHaiku(WebExtensionEventListenerType, const String& identifier, const String& infoJSON);
    void dispatchSessionsChangedEventHaiku();
    void dispatchContextualIdentitiesEventHaiku(WebExtensionEventListenerType, const String& infoJSON);
    void dispatchMenusShownEventHaiku(const String& infoJSON, const std::optional<WebExtensionTabParameters>&);
    void dispatchMenusHiddenEventHaiku();
    void dispatchDeclarativeNetRequestRuleMatchedDebugEventHaiku(const String& infoJSON);
#endif
    void dispatchTabsReplacedEvent(WebExtensionTabIdentifier replacedTabIdentifier, WebExtensionTabIdentifier newTabIdentifier);
    void dispatchTabsDetachedEvent(WebExtensionTabIdentifier, WebExtensionWindowIdentifier oldWindowIdentifier, uint64_t oldIndex);
    void dispatchTabsMovedEvent(WebExtensionTabIdentifier, WebExtensionWindowIdentifier, uint64_t oldIndex, uint64_t newIndex);
    void dispatchTabsAttachedEvent(WebExtensionTabIdentifier, WebExtensionWindowIdentifier newWindowIdentifier, uint64_t newIndex);
    void dispatchTabsActivatedEvent(WebExtensionTabIdentifier previousActiveTabIdentifier, WebExtensionTabIdentifier newActiveTabIdentifier, WebExtensionWindowIdentifier);
    void dispatchTabsHighlightedEvent(const Vector<WebExtensionTabIdentifier>&, WebExtensionWindowIdentifier);
    void dispatchTabsRemovedEvent(WebExtensionTabIdentifier, WebExtensionWindowIdentifier, WebExtensionContextWindowIsClosing);

    // Test
    void dispatchTestMessageEvent(const String& message, const String& argumentJSON, WebExtensionContentWorldType);
    void dispatchTestStartedEvent(const String& argumentJSON, WebExtensionContentWorldType);
    void dispatchTestFinishedEvent(const String& argumentJSON, WebExtensionContentWorldType);

    // Web Navigation
    void dispatchWebNavigationEvent(WebExtensionEventListenerType, WebExtensionTabIdentifier, const WebExtensionFrameParameters&, WallTime);
#if USE(SUMMIT_EXTENSIONS)
    void dispatchWebNavigationCreatedNavigationTargetEventHaiku(WebExtensionTabIdentifier sourceTab, WebExtensionFrameIdentifier sourceFrame, WebExtensionTabIdentifier tab, const URL&, WallTime);
#endif

    // Web Request
    void resourceLoadDidSendRequest(WebExtensionTabIdentifier, WebExtensionWindowIdentifier, const WebCore::ResourceRequest&, const ResourceLoadInfo&, const std::optional<IPC::FormDataReference>&, std::optional<WebCore::FrameIdentifier> mainFrameIdentifier);
    void resourceLoadDidBlockBeforeRequest(WebExtensionTabIdentifier, WebExtensionWindowIdentifier, const ResourceLoadInfo&, std::optional<WebCore::FrameIdentifier> mainFrameIdentifier);
    void resourceLoadDidPerformHTTPRedirection(WebExtensionTabIdentifier, WebExtensionWindowIdentifier, const WebCore::ResourceResponse&, const ResourceLoadInfo&, const WebCore::ResourceRequest& newRequest, std::optional<WebCore::FrameIdentifier> mainFrameIdentifier);
    void resourceLoadDidReceiveChallenge(WebExtensionTabIdentifier, WebExtensionWindowIdentifier, const WebCore::AuthenticationChallenge&, const ResourceLoadInfo&, std::optional<WebCore::FrameIdentifier> mainFrameIdentifier);
    void resourceLoadDidReceiveResponse(WebExtensionTabIdentifier, WebExtensionWindowIdentifier, const WebCore::ResourceResponse&, const ResourceLoadInfo&, std::optional<WebCore::FrameIdentifier> mainFrameIdentifier);
    void resourceLoadDidCompleteWithError(WebExtensionTabIdentifier, WebExtensionWindowIdentifier, const WebCore::ResourceResponse&, const WebCore::ResourceError&, const ResourceLoadInfo&, std::optional<WebCore::FrameIdentifier> mainFrameIdentifier);
#if USE(SUMMIT_EXTENSIONS)
    // Blocking webRequest: invokes only blocking listeners and replies with one
    // JSON BlockingResponse per listener (empty for no decision).
    void dispatchBlockingWebRequestHaiku(uint8_t phase, WebExtensionTabIdentifier, WebExtensionWindowIdentifier, const ResourceLoadInfo&, const WebCore::ResourceRequest&, const std::optional<IPC::FormDataReference>&, const std::optional<WebCore::ResourceResponse>&, const std::optional<WebCore::AuthenticationChallenge>&, std::optional<WebCore::FrameIdentifier> mainFrameIdentifier, CompletionHandler<void(Vector<String>&&)>&&);
#endif

    // Windows
    void dispatchWindowsEvent(WebExtensionEventListenerType, const std::optional<WebExtensionWindowParameters>&);

    // IPC::MessageReceiver
    void didReceiveMessage(IPC::Connection&, IPC::Decoder&) override;

    WebExtensionContextIdentifier m_unprivilegedIdentifier;
    Markable<WebExtensionContextIdentifier> m_privilegedIdentifier;
    WeakPtr<WebExtensionControllerProxy> m_extensionControllerProxy;
    URL m_baseURL;
    String m_uniqueIdentifier;
    HashSet<String> m_unsupportedAPIs;
    RefPtr<WebExtensionLocalization> m_localization;
    RefPtr<JSON::Value> m_manifest;
    bool m_usesStructuredCloneMessageSerialization { false };
    double m_manifestVersion { 0 };
    WebExtensionStorageAccessLevelMap m_storageAccessLevels;
    PAL::SessionID m_defaultSessionID { PAL::SessionID::defaultSessionID() };
    mutable PermissionsMap m_grantedPermissions;
    mutable WallTime m_nextGrantedPermissionsExpirationDate { WallTime::nan() };
    RefPtr<WebCore::DOMWrapperWorld> m_contentScriptWorld;
#if USE(SUMMIT_EXTENSIONS)
    std::optional<ContentWorldIdentifier> m_contentScriptWorldIdentifier;
#endif
    WeakFrameSet m_extensionContentFrames;
#if USE(SUMMIT_EXTENSIONS)
    WeakHashSet<WebExtensionMenuClickHandlerStore> m_menuClickHandlerStores;
#endif
    WeakPtr<WebPage> m_backgroundPage;
#if USE(SUMMIT_EXTENSIONS)
    Vector<std::pair<uint64_t, uint8_t>> m_blockingWebRequestDeliveriesHaiku;
    unsigned m_blockingWebRequestTimeoutsInARowHaiku { 0 };
#endif
#if ENABLE(WK_WEB_EXTENSIONS_OFFSCREEN)
    WeakPtr<WebPage> m_offscreenPage;
#endif
#if ENABLE(INSPECTOR_EXTENSIONS) || USE(SUMMIT_EXTENSIONS)
    WeakPageTabWindowMap m_inspectorPageMap;
    WeakPageTabWindowMap m_inspectorBackgroundPageMap;
#endif
#if USE(SUMMIT_EXTENSIONS)
    HashMap<uint64_t, String> m_devToolsThemesHaiku;
#endif
#if ENABLE(INSPECTOR_EXTENSIONS)
    Inspector::ExtensionAppearance m_inspectorAppearance { Inspector::ExtensionAppearance::Light };
#endif
    WeakPageTabWindowMap m_popupPageMap;
    WeakPageTabWindowMap m_tabPageMap;

#if USE(APPLE_INTERNAL_SDK) && __has_include(<WebKitAdditions/WebExtensionContextProxyAdditions.h>)
#include <WebKitAdditions/WebExtensionContextProxyAdditions.h>
#endif
};

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS)
