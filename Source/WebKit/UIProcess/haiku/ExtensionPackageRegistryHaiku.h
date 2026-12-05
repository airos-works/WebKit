/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS)
#include "WebExtension.h"
#include "WebExtensionContext.h"
#include "haiku/WebExtensionPackageSnapshotHaiku.h"
#include "SummitHaikuTypes.h"
#include <memory>
#include <wtf/HashMap.h>
#include <wtf/WorkQueue.h>

struct BWebKitExtensionLoadOptions;
struct BWebKitExtensionInstallation;

namespace WebKit {

struct WebExtensionXPISignatureHaiku;

// Main RunLoop owns requests and prepared WebKit objects. Only filesystem
// preparation runs on the serial worker; callbacks retain no native window.
class ExtensionPackageRegistryHaiku final : public std::enable_shared_from_this<ExtensionPackageRegistryHaiku> {
public:
    static std::shared_ptr<ExtensionPackageRegistryHaiku> create(Ref<WebExtensionController>&&, bool privateBrowsing);
    ~ExtensionPackageRegistryHaiku();
    void prepare(String&& path, const BMessenger&, uint64_t identifier);
    void cancel(uint64_t identifier);
    void discard(const String& token, const BMessenger&, uint64_t identifier);
    void load(const String& token, const BWebKitExtensionLoadOptions&, const BWebKitExtensionInstallation&, const BMessenger&, uint64_t identifier);
    void unload(const String& extensionIdentifier, const BMessenger&, uint64_t identifier);
    RefPtr<API::PageConfiguration> viewConfiguration(const String& extensionIdentifier) const;
    // The loaded extensions (developer tools: BWebKitContext::CreateExtensionDevToolsPages).
    Vector<Ref<WebExtensionContext>> loadedContexts() const;
    status_t setActionListener(const BMessenger&);
    void actions(const BMessenger& window, const BMessenger& reply, uint64_t identifier);
    // pageAction: the page action's button; clickDataJSON Firefox's OnClickData.
    void activateAction(const String& extensionIdentifier, const BMessenger& window, uint64_t loadIdentifier,
        uint64_t pageIdentifier, const BMessenger& reply, uint64_t identifier, bool pageAction = false, const String& clickDataJSON = { });
    // The extensions' items for one of the browser's menus (BWebKitContext::GetExtensionMenu).
    void extensionMenu(const String& extensionIdentifier, const String& context, std::optional<WebPageProxyIdentifier> tab, bool pageAction,
        const String& bookmarkIdentifier, const BMessenger& reply, uint64_t identifier);
    // The menu of extensionMenu() closed (menus.onHidden).
    void extensionMenuClosed();
    // What the browser tells extensions (BWebKitContext::NotifyExtensionUIEvent); all when extensionIdentifier is empty.
    void uiEvent(const String& extensionIdentifier, const String& event, const String& json, std::optional<WebPageProxyIdentifier> tab);
    // Load the action's popup hidden ahead of a click; no reply, no user gesture.
    void preloadAction(const String& extensionIdentifier, const BMessenger& window, uint64_t loadIdentifier, uint64_t pageIdentifier);
    // A click on one of the extension's notifications, or (button) a choice of
    // one of its buttons.
    void notificationClicked(const String& extensionIdentifier, const String& notification, std::optional<uint64_t> button);
    // The extension's notification went from the screen: closed by the person
    // (byUser) or timed out (notifications.onClosed). WPE embedders report it.
    void notificationClosed(const String& extensionIdentifier, const String& notification, bool byUser);
    // Keyboard shortcuts of the loaded extensions (BWebKitContext::GetExtensionCommands).
    void commands(const BMessenger& reply, uint64_t identifier);
    // The user pressed a command's keys in window: run it for its active tab.
    void performCommand(const String& extensionIdentifier, const String& command, const BMessenger& window);
    // A shortcut from the browser's settings; std::nullopt restores the manifest's.
    void setCommandShortcut(const String& extensionIdentifier, const String& command, const std::optional<String>& shortcut,
        const BMessenger& reply, uint64_t identifier);
    // Erase a removed (not loaded) extension's storage, website data and unpacked package.
    void removeData(const String& extensionIdentifier, const String& package, const BMessenger& reply, uint64_t identifier);
    // Private pages of contexts that share this registry's extensions.
    void setPrivateAccess(const String& extensionIdentifier, bool allowed);
    void shutdown();
    bool hasPendingPreparations() const { return m_inFlight; }

private:
    ExtensionPackageRegistryHaiku(Ref<WebExtensionController>&&, bool privateBrowsing);
    void complete(uint64_t, uint64_t operation, std::expected<WebExtensionPackageSnapshotHaiku, WebExtensionPackageErrorHaiku>&&, WebExtensionXPISignatureHaiku&&);
    static status_t reply(const BMessenger&, uint32 what, uint64_t, status_t, BMessage* = nullptr);
    void actionsDidChange();
    Ref<WebExtensionController> m_controller;
    const bool m_privateBrowsing;
    Ref<WorkQueue> m_queue;
    struct Request { BMessenger target; uint64_t operation; };
    HashMap<uint64_t, Request> m_requests;
    HashMap<String, Ref<WebExtension>> m_prepared;
    HashMap<String, Ref<WebExtensionContext>> m_loaded;
    BMessenger m_actionListener;
    // The extensions told of the browser menu on screen (menus.onShown).
    Vector<WeakPtr<WebExtensionContext>> m_menuShown;
    unsigned m_inFlight { 0 };
    uint64_t m_nextOperation { 0 };
    bool m_shutdown { false };
};

} // namespace WebKit
#endif
