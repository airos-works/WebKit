/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#include "config.h"
#include "SummitExtensionsWPE.h"
#include "haiku/WebExtensionContextMenusHaiku.h"
#include "ExtensionWebViewWPE.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS) && !PLATFORM(HAIKU)

#include "BrowserCommandBrokerHaiku.h"
#include "ExtensionActionPopupWPE.h"
#include "BrowserTabRegistryHaiku.h"
#include "DownloadRegistryHaiku.h"
#include "ExtensionPackageRegistryHaiku.h"
#include "WebExtensionDownloadsHaiku.h"
#include "WebExtensionManagementHaiku.h"
#include "WebExtensionPrivacyControllerHaiku.h"
#include "WebExtensionNamespacesHaiku.h"
#include "WebExtensionStagingDirectoryHaiku.h"
#include "APINavigationAction.h"
#include "APIPageConfiguration.h"
#include "APIWebsitePolicies.h"
#include "WebExtensionContext.h"
#include "WebExtensionController.h"
#include "WebPreferences.h"
#include "WebExtensionControllerConfiguration.h"
#include "WebKitBrowserCommandCodes.h"
#include "WebKitNetworkSessionPrivate.h"
#include "WebKitWebViewPrivate.h"
#include "WebPageProxy.h"
#include "WebKitWebsiteDataManagerPrivate.h"
#include "WebsiteDataStore.h"
#include <wtf/FileSystem.h>
#include <wtf/JSONValues.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/glib/GUniquePtr.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringToIntegerConversion.h>

// Summit's WebExtensions for WPE embedders (the Android app). It is the WPE
// counterpart of the extension part of BWebKitContext
// (UIProcess/API/haiku/WebKitContext.h), over the same shared objects: the
// WebExtensionController, ExtensionPackageRegistryHaiku (preparing, loading
// and unloading packages, actions, commands), the browser tab registry and
// the browser command broker.
//
// The embedder calls webkit_summit_extensions_request() with JSON requests,
// named after the BWebKitContext methods they stand for. Answers and events
// reach it as JSON through the sink given to
// webkit_summit_extensions_initialize(), as the BMessages a Haiku host gets:
// {"target": "<id>", "what": <code>, "fields": {...}}. Targets: 1 the browser
// (browser commands), 2 the action listener, 3 the replies to requests.

namespace WebKit {

static constexpr uint64_t browserTarget = 1;
static constexpr uint64_t actionTarget = 2;
static constexpr uint64_t replyTarget = 3;

struct SummitExtensionsHost {
    RefPtr<WebsiteDataStore> dataStore;
    // The private windows' store (webkit_summit_extensions_attach_private_session):
    // its pages get the same extensions, as a private BWebKitContext's do on
    // Haiku; only those allowed in private browsing see them.
    RefPtr<WebsiteDataStore> privateDataStore;
    RefPtr<WebExtensionController> controller;
    std::shared_ptr<ExtensionPackageRegistryHaiku> packages;
    // Extensions' downloads (the app handles the pages' own).
    std::shared_ptr<DownloadRegistryHaiku> downloads;
    // The extension whose page the embedder makes next ("pageFor").
    RefPtr<WebExtensionContext> nextPageExtension;
    bool nextPageIsPopup { false };
};

static SummitExtensionsHost& host()
{
    static NeverDestroyed<SummitExtensionsHost> host;
    return host;
}

WebExtensionController* summitExtensionsController(WebsiteDataStore& store)
{
    auto& h = host();
    return h.dataStore == &store || (h.privateDataStore == &store && h.dataStore) ? h.controller.get() : nullptr;
}

void summitExtensionsConfigurePage(API::PageConfiguration& configuration)
{
    RefPtr context = std::exchange(host().nextPageExtension, nullptr);
    bool popup = std::exchange(host().nextPageIsPopup, false);
    if (!context || !context->isLoaded())
        return;
    // As BWebKitContext::CreateExtensionView: the extension's own page
    // (options or another of its pages shown in a tab), or its action popup
    // (as ExtensionActionPopupHaiku makes one).
    RefPtr extensionConfiguration = context->webViewConfiguration(popup ? WebExtensionContext::WebViewPurpose::Popup : WebExtensionContext::WebViewPurpose::Tab);
    if (!extensionConfiguration)
        return;
    configuration.setContentSecurityPolicyModeForExtension(extensionConfiguration->contentSecurityPolicyModeForExtension());
    configuration.setCORSDisablingPatterns(Vector<String> { extensionConfiguration->corsDisablingPatterns() });
    configuration.setCrossOriginAccessControlCheckEnabled(false);
    configuration.setProcessDisplayName(String { extensionConfiguration->processDisplayName() });
    configuration.setRequiredWebExtensionBaseURL(URL { extensionConfiguration->requiredWebExtensionBaseURL() });
    configuration.setShouldRelaxThirdPartyCookieBlocking(WebCore::ShouldRelaxThirdPartyCookieBlocking::Yes);
    configuration.setMaskedURLSchemes({ });
    // A copy: the view's policies object may be shared with other views.
    Ref policies = configuration.defaultWebsitePolicies().copy();
    policies->setAutoplayPolicy(WebsiteAutoplayPolicy::Allow);
    if (auto userAgent = extensionConfiguration->defaultWebsitePolicies().customUserAgent(); !userAgent.isEmpty())
        policies->setCustomUserAgent(String { userAgent });
    configuration.setDefaultWebsitePolicies(WTF::move(policies));
    // The extension page's own preferences (as webViewConfiguration's), on a
    // copy of the view's, which belong to its WebKitSettings.
    Ref preferences = configuration.preferences().copy();
    Ref extensionPreferences = extensionConfiguration->preferences();
    preferences->setLogsPageMessagesToSystemConsoleEnabled(extensionPreferences->logsPageMessagesToSystemConsoleEnabled());
    preferences->setRequestIdleCallbackEnabled(true);
    preferences->setStorageAPIEnabled(true);
    preferences->setStorageAPIEstimateEnabled(true);
    preferences->setJavaScriptCanAccessClipboard(extensionPreferences->javaScriptCanAccessClipboard());
    preferences->setDOMPasteAllowed(extensionPreferences->domPasteAllowed());
    configuration.setPreferences(WTF::move(preferences));
}

bool summitExtensionsRefuseNavigation(WebPageProxy& page, API::NavigationAction& action)
{
    // As WebView::decidePolicyForNavigationAction on Haiku: a page made for an
    // extension (cross-origin checks off) shows only that extension's pages.
    // A web page it goes to (1Password's sign-in page) belongs in a normal
    // page, which the embedder is asked to make.
    // An extension's sign-in window reached its redirect address
    // (identity.launchWebAuthFlow, getAuthToken), as WebView.cpp on Haiku:
    // the navigation stops and the flow ends with the address.
    if (action.targetFrame() && action.targetFrame()->isMainFrame()) {
        if (RefPtr controller = page.webExtensionController(); controller && controller->interceptAuthFlowNavigationHaiku(page.identifier(), action.request().url()))
            return true;
    }
    const auto& base = page.configuration().requiredWebExtensionBaseURL();
    if (base.isEmpty() || !action.targetFrame() || !action.targetFrame()->isMainFrame())
        return false;
    const auto& url = action.request().url();
    if (protocolHostAndPortAreEqual(base, url))
        return false;
    if (url.protocolIsInHTTPFamily()) {
        NativeBrowserCommand message(B_WEBKIT_EXTERNAL_NAVIGATION_REQUESTED);
        message.AddString("url", url.string());
        message.AddString("page_identifier", String::number(page.identifier().toUInt64()));
        NativeBrowserTarget { browserTarget }.SendMessage(&message);
    }
    return true;
}

// chrome.idle: the embedder reports the person's input and the screen lock
// (the "userActivity" request); extensions ask (idleQueryStateHaiku).
static MonotonicTime& lastUserActivity()
{
    static MonotonicTime time = MonotonicTime::now();
    return time;
}
static bool screenLocked;

void WebExtensionContext::idleQueryStateHaiku(double detectionIntervalInSeconds, CompletionHandler<void(String&&)>&& completion)
{
    if (screenLocked)
        completion("locked"_s);
    else
        completion(MonotonicTime::now() - lastUserActivity() >= Seconds { detectionIntervalInSeconds } ? "idle"_s : "active"_s);
}

static void initialize(WebsiteDataStore& store, const String& storageDirectory)
{
    auto& h = host();
    if (h.controller)
        return;
    auto configuration = store.isPersistent() ? WebExtensionControllerConfiguration::createDefault() : WebExtensionControllerConfiguration::createNonPersistent();
    if (store.isPersistent() && !storageDirectory.isEmpty()) {
        configuration->setStorageDirectory(storageDirectory);
        // Packages are staged and their unpacked archives cached beside the
        // storage, as in air/OS's profile (WebViewContextHaiku.cpp): the
        // system temporary directory kept a copy of every extension from
        // every run (the process is killed, not quit, so nothing removed
        // them), and each start unpacked every archive again.
        setWebExtensionStagingDirectoryHaiku(FileSystem::parentPath(storageDirectory));
    }
    configuration->setDefaultWebsiteDataStore(&store);
    h.dataStore = &store;
    h.controller = WebExtensionController::create(WTF::move(configuration));
    h.controller->nativeBrowserCommands()->setListener(NativeBrowserTarget { browserTarget });
    h.packages = ExtensionPackageRegistryHaiku::create(*h.controller, !store.isPersistent());
    // chrome.downloads: what extensions download goes beside their storage,
    // and the app hears of it (downloadsTargetWPE) to put the finished file in
    // the shared Downloads. Pages' own downloads stay the app's (wpeview).
    if (store.isPersistent() && !storageDirectory.isEmpty()) {
        auto directory = FileSystem::pathByAppendingComponent(FileSystem::parentPath(storageDirectory), "downloads"_s);
        if (FileSystem::makeAllDirectories(directory)) {
            h.downloads = DownloadRegistryHaiku::create();
            h.downloads->setDirectory(makeUTF8CString(directory).legacyCStringPointer());
            h.downloads->setListener(NativeBrowserTarget { downloadsTargetWPE });
            h.controller->nativeDownloads().attach(h.downloads, false,
                [](const String&, const String&, const String&, int64_t, uint64_t, uint64_t&) -> status_t {
                    return B_NOT_SUPPORTED;
                });
        }
    }
    h.packages->setActionListener(NativeBrowserTarget { actionTarget });
    // The browser's own downloads the app reports ("pageDownload"):
    // downloads.cancel() asks the app to stop one.
    h.controller->nativeDownloads().setExternalCanceller([](uint64_t engine) {
        NativeBrowserCommand message(summitDownloadCancelWPE);
        if (message.AddString("download", String::number(engine & ~WebExtensionDownloadsHaiku::externalDownloadBit)) == B_OK)
            NativeBrowserTarget { downloadsTargetWPE }.SendMessage(&message);
    });
    // proxy.settings (BWebKitContext::SetExtensionProxyHandler): the app
    // applies the controlling extension's value to its sessions.
    setExtensionProxyHandlerHaiku([](const String& regularJSON, const String& regularExtension, const String& privateJSON, const String& privateExtension) {
        NativeBrowserCommand message(summitProxyChangedWPE);
        if (message.AddString("regular", regularJSON) == B_OK && message.AddString("regular_extension", regularExtension) == B_OK
            && message.AddString("private", privateJSON) == B_OK && message.AddString("private_extension", privateExtension) == B_OK)
            NativeBrowserTarget { browserTarget }.SendMessage(&message);
    });
}

static Vector<WebPageProxyIdentifier> pagesFrom(const JSON::Object& request, const String& key)
{
    Vector<WebPageProxyIdentifier> pages;
    if (RefPtr list = request.getArray(key)) {
        for (auto& value : *list) {
            auto number = parseInteger<uint64_t>(value->asString());
            if (number && *number)
                pages.append(ObjectIdentifier<WebPageProxyIdentifierType>(*number));
        }
    }
    return pages;
}

static uint64_t numberFrom(const JSON::Object& request, const String& key)
{
    if (auto text = request.getString(key); !text.isNull())
        return parseInteger<uint64_t>(text).value_or(0);
    return static_cast<uint64_t>(request.getDouble(key).value_or(0));
}

static status_t statusFrom(const String& name)
{
    static constexpr std::pair<ASCIILiteral, status_t> statuses[] = {
        { "B_OK"_s, B_OK }, { "B_ERROR"_s, B_ERROR }, { "B_BAD_VALUE"_s, B_BAD_VALUE }, { "B_NOT_ALLOWED"_s, B_NOT_ALLOWED },
        { "B_NOT_SUPPORTED"_s, B_NOT_SUPPORTED }, { "B_CANCELED"_s, B_CANCELED }, { "B_BUSY"_s, B_BUSY },
        { "B_PERMISSION_DENIED"_s, B_PERMISSION_DENIED }, { "B_TIMED_OUT"_s, B_TIMED_OUT }, { "B_ENTRY_NOT_FOUND"_s, B_ENTRY_NOT_FOUND },
    };
    for (auto& [text, status] : statuses) {
        if (name == text)
            return status;
    }
    return B_ERROR;
}

static String handle(const JSON::Object& request)
{
    auto& h = host();
    if (!h.controller)
        return "{\"error\":\"not initialized\"}"_s;
    auto op = request.getString("op"_s);
    auto identifier = numberFrom(request, "id"_s);
    NativeBrowserTarget reply { replyTarget };

    if (op == "prepare"_s) {
        // BWebKitContext::PrepareExtension: unpacks and checks a package
        // (directory, .xpi, .crx or .zip); the reply names a token to load.
        h.packages->prepare(request.getString("path"_s), reply, identifier);
    } else if (op == "discard"_s)
        h.packages->discard(request.getString("token"_s), reply, identifier);
    else if (op == "load"_s) {
        BWebKitExtensionLoadOptions options;
        options.uniqueIdentifier = makeUTF8CString(request.getString("uniqueIdentifier"_s)).toStdString();
        options.expectedFingerprint = makeUTF8CString(request.getString("expectedFingerprint"_s)).toStdString();
        auto purpose = request.getString("purpose"_s);
        options.purpose = purpose == "startup"_s ? BWebKitExtensionLoadOptions::Purpose::BrowserStartup
            : purpose == "browserUpdate"_s ? BWebKitExtensionLoadOptions::Purpose::BrowserUpdate
            : purpose == "extensionUpdate"_s ? BWebKitExtensionLoadOptions::Purpose::ExtensionUpdate
            : BWebKitExtensionLoadOptions::Purpose::UserApproved;
        for (auto key : { "permissions"_s, "origins"_s }) {
            if (RefPtr list = request.getArray(key)) {
                for (auto& value : *list)
                    (key == "permissions"_s ? options.permissions : options.origins).push_back(makeUTF8CString(value->asString()).toStdString());
            }
        }
        options.allowFileURLs = request.getBoolean("allowFileURLs"_s).value_or(false);
        options.allowPrivateBrowsing = request.getBoolean("allowPrivateBrowsing"_s).value_or(false);
        BWebKitExtensionInstallation installation;
        installation.identifier = makeUTF8CString(request.getString("installation"_s)).toStdString();
        installation.order = numberFrom(request, "order"_s);
        h.packages->load(request.getString("token"_s), options, installation, reply, identifier);
    } else if (op == "unload"_s)
        h.packages->unload(request.getString("extension"_s), reply, identifier);
    else if (op == "removeData"_s) {
        // BWebKitContext::RemoveExtensionData: a removed extension's storage, its website data and its unpacked
        // package ("package": the package's path), once it is unloaded.
        h.packages->removeData(request.getString("extension"_s), request.getString("package"_s), reply, identifier);
    } else if (op == "actions"_s)
        h.packages->actions(NativeBrowserTarget { numberFrom(request, "window"_s) }, reply, identifier);
    else if (op == "activateAction"_s) {
        // "pageAction": the page action's button; "clickData": Firefox's OnClickData.
        h.packages->activateAction(request.getString("extension"_s), NativeBrowserTarget { numberFrom(request, "window"_s) },
            numberFrom(request, "load"_s), numberFrom(request, "page"_s), reply, identifier,
            request.getBoolean("pageAction"_s).value_or(false), request.getString("clickData"_s));
    } else if (op == "extensionMenu"_s) {
        // BWebKitContext::GetExtensionMenu: "context" ("action", "tab",
        // "bookmark", "tools_menu"), "extension", "page" (the tab), "pageAction", "bookmark".
        auto page = numberFrom(request, "page"_s);
        h.packages->extensionMenu(request.getString("extension"_s), request.getString("context"_s),
            page ? std::optional { ObjectIdentifier<WebPageProxyIdentifierType>(page) } : std::nullopt,
            request.getBoolean("pageAction"_s).value_or(false), request.getString("bookmark"_s), reply, identifier);
    } else if (op == "extensionMenuClosed"_s)
        h.packages->extensionMenuClosed();
    else if (op == "uiEvent"_s) {
        // BWebKitContext::NotifyExtensionUIEvent: "extension" (or all), "event", "json", "page".
        auto page = numberFrom(request, "page"_s);
        h.packages->uiEvent(request.getString("extension"_s), request.getString("event"_s), request.getString("json"_s),
            page ? std::optional { ObjectIdentifier<WebPageProxyIdentifierType>(page) } : std::nullopt);
    } else if (op == "commands"_s)
        h.packages->commands(reply, identifier);
    else if (op == "performCommand"_s)
        h.packages->performCommand(request.getString("extension"_s), request.getString("command"_s), NativeBrowserTarget { numberFrom(request, "window"_s) });
    else if (op == "setPrivateAccess"_s)
        h.packages->setPrivateAccess(request.getString("extension"_s), request.getBoolean("allowed"_s).value_or(false));
    else if (op == "userActivity"_s) {
        // {"locked": true} when the screen locks; input, or unlocking, is activity.
        screenLocked = request.getBoolean("locked"_s).value_or(false);
        if (!screenLocked)
            lastUserActivity() = MonotonicTime::now();
    } else if (op == "contextMenuItems"_s) {
        // The extensions' items of the open context menu (ExtensionWebViewWPE.h).
        return makeString("{\"menus\":"_s, extensionContextMenuItemsWPE(), '}');
    } else if (op == "performContextMenuItem"_s) {
        if (auto token = request.getDouble("token"_s); token && *token > 0)
            performExtensionMenuItemHaiku(static_cast<uint64_t>(*token));
    } else if (op == "contextMenuClosed"_s)
        extensionContextMenuClosedWPE();
    else if (op == "notificationClicked"_s) {
        // The notification, or one of its buttons ("button": its index).
        std::optional<uint64_t> button;
        if (auto index = request.getDouble("button"_s); index && *index >= 0)
            button = static_cast<uint64_t>(*index);
        h.packages->notificationClicked(request.getString("extension"_s), request.getString("notification"_s), button);
    }
    else if (op == "setWindowTabs"_s) {
        // BWebKitContext::SetBrowserWindowTabs: a window's tabs (pages) in order.
        auto active = numberFrom(request, "active"_s);
        auto result = h.controller->nativeBrowserTabs()->update(NativeBrowserTarget { numberFrom(request, "window"_s) }, pagesFrom(request, "pages"_s),
            active ? std::optional { ObjectIdentifier<WebPageProxyIdentifierType>(active) } : std::nullopt, request.getBoolean("focused"_s).value_or(false));
        if (!result)
            return "{\"error\":\"bad window\"}"_s;
        return makeString("{\"window\":\""_s, *result, "\"}"_s);
    } else if (op == "pageFor"_s) {
        // The next page the embedder makes shows this URL: an extension's
        // page gets that extension's configuration. Answers its identity.
        URL url { request.getString("url"_s) };
        h.nextPageExtension = nullptr;
        h.nextPageIsPopup = request.getString("purpose"_s) == "popup"_s;
        for (Ref context : h.packages->loadedContexts()) {
            if (url.isValid() && context->isURLForThisExtension(url)) {
                h.nextPageExtension = context.copyRef();
                return makeString("{\"extension\":"_s, JSON::Value::create(context->uniqueIdentifier())->toJSONString(), '}');
            }
        }
        return "{}"_s;
    } else if (op == "attachPopup"_s || op == "popupClosed"_s) {
        // The app's page for the popup it was asked to show (made after
        // "pageFor" with purpose "popup"), or the person closed it.
        RefPtr<WebExtensionContext> context;
        for (Ref candidate : h.packages->loadedContexts()) {
            if (candidate->uniqueIdentifier() == request.getString("extension"_s))
                context = candidate.ptr();
        }
        if (!context)
            return "{\"error\":\"no extension\"}"_s;
        if (op == "popupClosed"_s) {
            ExtensionActionPopupHaiku::closedByEmbedder(*context);
            return "{}"_s;
        }
        auto page = numberFrom(request, "page"_s);
        for (Ref candidate : h.controller->allPages()) {
            if (candidate->identifier().toUInt64() == page)
                return ExtensionActionPopupHaiku::attach(*context, candidate) ? "{}"_s : "{\"error\":\"no popup\"}"_s;
        }
        return "{\"error\":\"no page\"}"_s;
    } else if (op == "setTabDiscarded"_s) {
        // BWebKitContext::SetBrowserTabDiscarded: a tab without a live page
        // (the app's placeholder) keeps its address and title for extensions.
        auto page = numberFrom(request, "page"_s);
        if (!page)
            return "{\"error\":\"no page\"}"_s;
        std::optional<BrowserTabRegistryHaiku::DiscardedTab> tab;
        if (request.getBoolean("discarded"_s).value_or(false))
            tab = BrowserTabRegistryHaiku::DiscardedTab { request.getString("url"_s), request.getString("title"_s) };
        h.controller->nativeBrowserTabs()->setDiscarded(ObjectIdentifier<WebPageProxyIdentifierType>(page), WTF::move(tab));
    } else if (op == "setTabPinned"_s) {
        // BWebKitContext::SetBrowserTabPinned.
        if (auto page = numberFrom(request, "page"_s))
            h.controller->nativeBrowserTabs()->setPinned(ObjectIdentifier<WebPageProxyIdentifierType>(page), request.getBoolean("pinned"_s).value_or(false));
    } else if (op == "setTabProperties"_s) {
        // BWebKitContext::SetBrowserTabProperties: "page", and any of "hidden"
        // (bool), "attention" (bool), "split_view" (number, -1: none).
        auto page = numberFrom(request, "page"_s);
        if (!page)
            return "{\"error\":\"no page\"}"_s;
        auto identifier = ObjectIdentifier<WebPageProxyIdentifierType>(page);
        auto registry = h.controller->nativeBrowserTabs();
        auto& extras = registry->extras(identifier);
        uint32_t changes = 0;
        if (auto hidden = request.getBoolean("hidden"_s); hidden && *hidden != extras.hidden) {
            extras.hidden = *hidden;
            changes |= BrowserTabRegistryHaiku::TabChangeHidden;
        }
        if (auto attention = request.getBoolean("attention"_s); attention && *attention != extras.attention) {
            extras.attention = *attention;
            changes |= BrowserTabRegistryHaiku::TabChangeAttention;
        }
        if (auto split = request.getDouble("split_view"_s)) {
            int32_t value = std::max(static_cast<int32_t>(*split), -1);
            if (value != extras.splitView) {
                extras.splitView = value;
                changes |= BrowserTabRegistryHaiku::TabChangeSplitView;
            }
        }
        registry->tabDidChange(identifier, changes);
    } else if (op == "setWindowProperties"_s) {
        // BWebKitContext::SetBrowserWindowProperties: "window", and "type"
        // ("normal", "popup") and "state" ("normal", "minimized",
        // "maximized", "fullscreen").
        auto window = numberFrom(request, "window"_s);
        if (!window)
            return "{\"error\":\"no window\"}"_s;
        auto& extras = h.controller->nativeBrowserTabs()->windowExtras(NativeBrowserTarget { window });
        if (auto type = request.getString("type"_s); type == "normal"_s || type == "popup"_s)
            extras.type = type;
        if (auto state = request.getString("state"_s); state == "normal"_s || state == "minimized"_s || state == "maximized"_s || state == "fullscreen"_s)
            extras.state = state;
    } else if (op == "setTabReader"_s) {
        // BWebKitContext::SetBrowserTabReader: Reader view can show the page (available) and does (active).
        auto page = numberFrom(request, "page"_s);
        if (!page)
            return "{\"error\":\"no page\"}"_s;
        auto identifier = ObjectIdentifier<WebPageProxyIdentifierType>(page);
        if (h.controller->nativeBrowserTabs()->setReader(identifier, { request.getBoolean("available"_s).value_or(false), request.getBoolean("active"_s).value_or(false) }))
            h.controller->didChangeTabReaderModeHaiku(identifier);
    } else if (op == "setWindowTabGroups"_s) {
        // BWebKitContext::SetBrowserWindowTabGroups: "groups", each {id,
        // title, color, collapsed, pages (its tabs in order)}; after setWindowTabs.
        Vector<BrowserTabRegistryHaiku::TabGroup> groups;
        if (RefPtr list = request.getArray("groups"_s)) {
            for (auto& value : *list) {
                RefPtr object = value->asObject();
                if (!object)
                    continue;
                BrowserTabRegistryHaiku::TabGroup group;
                group.identifier = static_cast<int32_t>(numberFrom(*object, "id"_s));
                group.title = object->getString("title"_s);
                group.color = object->getString("color"_s);
                group.collapsed = object->getBoolean("collapsed"_s).value_or(false);
                group.pages = pagesFrom(*object, "pages"_s);
                groups.append(WTF::move(group));
            }
        }
        if (h.controller->nativeBrowserTabs()->setWindowGroups(NativeBrowserTarget { numberFrom(request, "window"_s) }, WTF::move(groups)) != B_OK)
            return "{\"error\":\"bad groups\"}"_s;
    } else if (op == "sessionsChanged"_s) {
        // BWebKitContext::NotifySessionsChanged.
        h.controller->didChangeSessionsHaiku();
    } else if (op == "extensionsChanged"_s) {
        // BWebKitContext::NotifyExtensionsChanged: "event", "extension", "json".
        webExtensionsChangedHaiku(*h.controller, request.getString("event"_s), request.getString("extension"_s), request.getString("json"_s));
    } else if (op == "notificationClosed"_s) {
        // The desktop's notification went away: closed by the person (byUser) or timed out.
        h.packages->notificationClosed(request.getString("extension"_s), request.getString("notification"_s), request.getBoolean("byUser"_s).value_or(false));
    } else if (op == "pageDownload"_s) {
        // A download of a normal window's page (the app's WebKitDownload) for
        // chrome.downloads, as the registry reports its own: "event"
        // ("started", "progress", "finished"), "download" (the app's
        // identifier), "url", "finalUrl", "path", "mimeType", "received",
        // "total" (-1: unknown), and when finished "result" ("succeeded",
        // "failed", "cancelled") and "error" (a description).
        auto event = request.getString("event"_s);
        DownloadRegistryEventHaiku notification;
        if (event == "started"_s)
            notification.type = DownloadRegistryEventHaiku::Type::Started;
        else if (event == "progress"_s)
            notification.type = DownloadRegistryEventHaiku::Type::Progress;
        else if (event == "finished"_s)
            notification.type = DownloadRegistryEventHaiku::Type::Finished;
        else
            return "{\"error\":\"bad event\"}"_s;
        auto download = numberFrom(request, "download"_s);
        if (!download || (download & WebExtensionDownloadsHaiku::externalDownloadBit))
            return "{\"error\":\"bad download\"}"_s;
        notification.identifier = download | WebExtensionDownloadsHaiku::externalDownloadBit;
        notification.url = request.getString("url"_s);
        notification.finalURL = request.getString("finalUrl"_s);
        notification.path = request.getString("path"_s);
        notification.mimeType = request.getString("mimeType"_s);
        notification.currentSize = static_cast<uint64_t>(std::max(0.0, request.getDouble("received"_s).value_or(0)));
        notification.expectedSize = static_cast<int64_t>(request.getDouble("total"_s).value_or(-1));
        auto result = request.getString("result"_s);
        notification.result = result == "succeeded"_s ? B_WEBKIT_DOWNLOAD_SUCCEEDED : result == "cancelled"_s ? B_WEBKIT_DOWNLOAD_CANCELLED : B_WEBKIT_DOWNLOAD_FAILED;
        notification.errorDescription = request.getString("error"_s);
        h.controller->nativeDownloads().observe(notification);
    } else if (op == "historyChanged"_s) {
        // BWebKitContext::NotifyHistoryChanged: "visited" or "removed", with
        // the history item or what was removed (core/ExtensionBrowserData).
        auto event = request.getString("event"_s);
        if (event != "visited"_s && event != "removed"_s && event != "titleChanged"_s)
            return "{\"error\":\"bad event\"}"_s;
        h.controller->didChangeHistoryHaiku(event == "visited"_s ? WebExtensionEventListenerType::HistoryOnVisited
            : event == "titleChanged"_s ? WebExtensionEventListenerType::HistoryOnTitleChanged : WebExtensionEventListenerType::HistoryOnVisitRemoved,
            request.getString("json"_s));
    } else if (op == "extensionEvent"_s) {
        // BWebKitContext::NotifyExtensionEvent: an event of the namespaces
        // of #393-#395, with a JSON array of the listeners' arguments.
        if (!dispatchExtensionNamespaceEventHaiku(*h.controller, request.getString("event"_s), request.getString("json"_s)))
            return "{\"error\":\"bad event\"}"_s;
    } else if (op == "bookmarksChanged"_s) {
        // BWebKitContext::NotifyBookmarksChanged (BookmarkChangeReporter's events).
        auto event = request.getString("event"_s);
        std::optional<WebExtensionEventListenerType> type;
        if (event == "created"_s)
            type = WebExtensionEventListenerType::BookmarksOnCreated;
        else if (event == "removed"_s)
            type = WebExtensionEventListenerType::BookmarksOnRemoved;
        else if (event == "changed"_s)
            type = WebExtensionEventListenerType::BookmarksOnChanged;
        else if (event == "moved"_s)
            type = WebExtensionEventListenerType::BookmarksOnMoved;
        else if (event == "childrenReordered"_s)
            type = WebExtensionEventListenerType::BookmarksOnChildrenReordered;
        else if (event == "importBegan"_s)
            type = WebExtensionEventListenerType::BookmarksOnImportBegan;
        else if (event == "importEnded"_s)
            type = WebExtensionEventListenerType::BookmarksOnImportEnded;
        if (!type)
            return "{\"error\":\"bad event\"}"_s;
        h.controller->didChangeBookmarksHaiku(*type, request.getString("id"_s), request.getString("json"_s));
    } else if (op == "respond"_s) {
        // BWebKitContext::RespondToBrowserCommand(WithData).
        BrowserCommandBrokerHaiku::Result result;
        result.status = statusFrom(request.getString("status"_s));
        result.error = request.getString("error"_s);
        result.createdPages = pagesFrom(request, "pages"_s);
        result.data = request.getString("data"_s);
        h.controller->nativeBrowserCommands()->respond(numberFrom(request, "identifier"_s), WTF::move(result));
    } else
        return "{\"error\":\"unknown request\"}"_s;
    return "{}"_s;
}

} // namespace WebKit

using namespace WebKit;

extern "C" {

typedef void (*WebKitSummitExtensionsSink)(const char* json, void* userData);

// Starts Summit's WebExtensions for the pages of the session. Call once, on
// the main thread, before making web views. storageDirectory keeps the
// extensions' storage (empty: the session's own). Pages made afterwards with
// the session get the extensions.
WEBKIT_API void webkit_summit_extensions_initialize(WebKitNetworkSession* session, const char* storageDirectory, WebKitSummitExtensionsSink sink, void* userData)
{
    NativeBrowserTarget::setEmbedderSink(sink, userData);
    initialize(webkitWebsiteDataManagerGetDataStore(webkit_network_session_get_website_data_manager(session)), String::fromUTF8(storageDirectory));
}

// The identifier browser commands and the tab lists name a page by (its
// WebPageProxyIdentifier, as BWebView::PageIdentifier() on Haiku; not
// webkit_web_view_get_page_id(), the web process's page).
WEBKIT_API guint64 webkit_summit_extensions_page_identifier(WebKitWebView* webView)
{
    return webView ? webkitWebViewGetPage(webView).identifier().toUInt64() : 0;
}

// Pages of this session (the private windows': an ephemeral session) get the
// extensions too, after webkit_summit_extensions_initialize(), as on Haiku a
// private BWebKitContext made with an extension host: the extensions allowed
// in private browsing see its pages as incognito tabs. Call before making its
// first web view. NULL lets go of the last one (its windows have gone).
WEBKIT_API void webkit_summit_extensions_attach_private_session(WebKitNetworkSession* session)
{
    auto& h = host();
    if (!session) {
        h.privateDataStore = nullptr;
        return;
    }
    if (!h.controller)
        return;
    Ref store = webkitWebsiteDataManagerGetDataStore(webkit_network_session_get_website_data_manager(session));
    if (store->isPersistent() || store.ptr() == h.dataStore)
        return;
    h.privateDataStore = WTF::move(store);
}

// Handles a request (JSON, see above). Returns a JSON answer to free with g_free().
WEBKIT_API char* webkit_summit_extensions_request(const char* json)
{
    RefPtr value = JSON::Value::parseJSON(String::fromUTF8(json));
    RefPtr request = value ? value->asObject() : nullptr;
    auto answer = request ? handle(*request) : "{\"error\":\"bad request\"}"_s;
    return g_strdup(makeUTF8CString(answer).legacyCStringPointer());
}

} // extern "C"

#endif
