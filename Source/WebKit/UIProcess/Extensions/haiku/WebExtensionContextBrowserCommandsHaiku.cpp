/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "WebExtensionContext.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "APIFrameInfo.h"
#include "APINavigationAction.h"
#include "APINavigationClient.h"
#include "APINavigationResponse.h"
#include "APIWebsitePolicies.h"
#include "APIPageConfiguration.h"
#include "BrowserCommandBrokerHaiku.h"
#include "BrowserTabRegistryHaiku.h"
#include "ContextualIdentitiesHaiku.h"
#include "WebExtensionCookieStoreIdentifier.h"
#include "WebExtensionPackageFamily.h"
#include "WebsiteDataRecord.h"
#include "WebsiteDataType.h"
#include "WebExtensionContextProxyMessages.h"
#include "WebExtensionController.h"
#include "WebExtensionManagementHaiku.h"
#include "WebExtensionPermission.h"
#include "WebExtensionTab.h"
#include "WebExtensionTabsExtraHaiku.h"
#include "WebExtensionUtilities.h"
#include "WebExtensionWindow.h"
#include "WebKitContext.h"
#include "WebPageProxy.h"
#include "WebViewPrivate.h"
#include "WebsiteDataStore.h"
#include "SummitHaikuTypes.h"
#include "SummitWebPagePreferences.h"
#include "FrameInfoData.h"
#include "PageLoadState.h"
#include "WebFramePolicyListenerProxy.h"
#include "WebFrameProxy.h"
#include "WebPreferences.h"
#include "WebProcessPool.h"
#include <WebCore/ResourceError.h>
#include <WebCore/ResourceRequest.h>
#include <wtf/HashSet.h>
#include <wtf/JSONValues.h>
#include <pal/text/TextEncoding.h>
#include <wtf/text/StringToIntegerConversion.h>

namespace WebKit {

static String nativeBrowserCommandError(const BrowserCommandBrokerHaiku::Result& result)
{
    // The host's text reaches extension script; keep it short and printable.
    if (!result.error.isEmpty() && !result.error.contains('\0'))
        return result.error.left(512);
    switch (result.status) {
    case B_NO_INIT:
    case B_NOT_SUPPORTED:
        return "it is not implemented"_s;
    case B_TIMED_OUT:
        return "the browser did not respond in time"_s;
    case B_CANCELED:
        return "the request was cancelled"_s;
    case B_NOT_ALLOWED:
    case B_PERMISSION_DENIED:
        return "the browser did not allow the request"_s;
    case B_BUSY:
        return "too many browser requests are pending"_s;
    default:
        return "the browser could not complete the request"_s;
    }
}

void WebExtensionContext::sendNativeBrowserCommand(BMessage&& message, const String& apiName, CompletionHandler<void(NativeBrowserCommandResult&&)>&& completion)
{
    RefPtr controller = extensionController();
    auto commands = controller ? controller->nativeBrowserCommands() : nullptr;
    if (!isLoaded() || !commands) {
        // Keep the asynchronous contract of the broker for every failure.
        RunLoop::mainSingleton().dispatch([apiName = apiName.isolatedCopy(), completion = WTF::move(completion)]() mutable {
            completion(toWebExtensionError(apiName, nullString(), "the extension is not loaded"_s));
        });
        return;
    }
    // Attribution only: the host decides how to present extension-made changes.
    message.AddString("extension_identifier", makeUTF8CString(uniqueIdentifier()).legacyCStringPointer());
    message.AddString("extension_name", makeUTF8CString(protect(extension())->displayName()).legacyCStringPointer());
    auto loadIdentifier = privilegedIdentifier();
    commands->request(loadIdentifier.toUInt64(), WTF::move(message),
        [this, protectedThis = Ref { *this }, loadIdentifier, apiName, completion = WTF::move(completion)](BrowserCommandBrokerHaiku::Result&& result) mutable {
            // The same context object can be unloaded and loaded again while
            // the host works. Its privileged identifier is per load.
            if (!isLoaded() || !m_privilegedIdentifier || *m_privilegedIdentifier != loadIdentifier) {
                completion(toWebExtensionError(apiName, nullString(), "the extension is not loaded"_s));
                return;
            }
            if (result.status != B_OK) {
                completion(toWebExtensionError(apiName, nullString(), nativeBrowserCommandError(result)));
                return;
            }
            completion(WTF::move(result.createdPages));
        });
}

// A browser command for a namespace answered by the browser (history,
// bookmarks, search, browsingData): the permission is the namespace's name.
// Null when the method is unknown, the permission is missing or memory ran out.
static std::optional<BMessage> nativeNamespaceQueryHaiku(WebExtensionContext& context, uint32_t command, ASCIILiteral namespaceName,
    std::span<const ASCIILiteral> methods, const String& method, const String& argumentsJSON, const String& apiName,
    CompletionHandler<void(std::expected<String, WebExtensionError>&&)>& completion)
{
    if (std::ranges::find(methods, method) == methods.end() || !context.hasPermission(String { namespaceName })) {
        completion(toWebExtensionError(apiName, nullString(), "permission denied"_s));
        return std::nullopt;
    }
    BMessage message(B_WEBKIT_BROWSER_COMMAND);
    if (message.AddUInt32("command", command) != B_OK
        || message.AddString("method", makeUTF8CString(method).legacyCStringPointer()) != B_OK
        || message.AddString("arguments", makeUTF8CString(argumentsJSON).legacyCStringPointer()) != B_OK) {
        completion(toWebExtensionError(apiName, nullString(), "out of memory"_s));
        return std::nullopt;
    }
    return message;
}

void WebExtensionContext::historyQueryHaiku(const String& method, const String& argumentsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    auto apiName = makeString("history."_s, method, "()"_s);
    static constexpr std::array methods { "search"_s, "getVisits"_s, "addUrl"_s, "deleteUrl"_s, "deleteRange"_s, "deleteAll"_s };
    // History is the browser's own, not a private window's.
    if (auto message = nativeNamespaceQueryHaiku(*this, B_WEBKIT_BROWSER_HISTORY, "history"_s, methods, method, argumentsJSON, apiName, completion))
        sendNativeBrowserQueryHaiku(WTF::move(*message), apiName, WTF::move(completion));
}

void WebExtensionContext::bookmarksQueryHaiku(const String& method, const String& argumentsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    auto apiName = makeString("bookmarks."_s, method, "()"_s);
    static constexpr std::array methods { "get"_s, "getChildren"_s, "getRecent"_s, "getTree"_s, "getSubTree"_s, "search"_s,
        "create"_s, "move"_s, "update"_s, "remove"_s, "removeTree"_s };
    if (auto message = nativeNamespaceQueryHaiku(*this, B_WEBKIT_BROWSER_BOOKMARKS, "bookmarks"_s, methods, method, argumentsJSON, apiName, completion))
        sendNativeBrowserQueryHaiku(WTF::move(*message), apiName, WTF::move(completion));
}

// Chrome's sidePanel.setPanelBehavior({openPanelOnActionClick}), kept in the
// extension's state as Chrome keeps it across launches.
static constexpr auto sidePanelOpensOnActionClickKey = "SidePanelOpensOnActionClick"_s;

bool WebExtensionContext::sidePanelOpensOnActionClickHaiku()
{
    return m_state && hasPermission("sidePanel"_s) && m_state->getBoolean(sidePanelOpensOnActionClickKey).value_or(false);
}

void WebExtensionContext::sidebarActionHaiku(const String& requestedMethod, const String& argumentsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    // tabs.group(), tabs.ungroup() and tabGroups share this message (WebExtensionContext.h).
    if (requestedMethod.startsWith("tabGroups."_s)) {
        tabGroupsHaiku(requestedMethod.substring(10), argumentsJSON, WTF::move(completion));
        return;
    }
    // So do chrome.debugger and runtime.getContexts (WebExtensionContextAPIDebuggerHaiku.cpp).
    if (requestedMethod.startsWith("debugger."_s)) {
        debuggerHaiku(requestedMethod.substring(9), argumentsJSON, WTF::move(completion));
        return;
    }
    if (requestedMethod == "runtime.getContexts"_s) {
        runtimeGetContextsHaiku(argumentsJSON, WTF::move(completion));
        return;
    }
    // management.* and runtime's update and uninstall functions: the browser
    // answers (WebExtensionContextAPIManagementHaiku.cpp).
    if (requestedMethod.startsWith("management."_s) || requestedMethod == "runtime.setUninstallURL"_s || requestedMethod == "runtime.requestUpdateCheck"_s) {
        webExtensionManagementQueryHaiku(*this, requestedMethod, argumentsJSON, WTF::move(completion));
        return;
    }
    // And tabs and find methods beyond the upstream messages (WebExtensionTabsExtraHaiku.cpp).
    if (requestedMethod.startsWith("tabs."_s) || requestedMethod.startsWith("find."_s)) {
        webExtensionTabsExtraHaiku(*this, requestedMethod, argumentsJSON, WTF::move(completion));
        return;
    }
    // And the browser's own parts (WebExtensionContextUIHaiku.cpp).
    if (requestedMethod.startsWith("summit."_s)) {
        summitUIHaiku(requestedMethod.substring(7), argumentsJSON, WTF::move(completion));
        return;
    }
    // sidePanel.setOptions/getOptions for one tab keep that tab's options.
    if (requestedMethod == "sidePanel.setOptions"_s || requestedMethod == "sidePanel.getOptions"_s) {
        RefPtr value = JSON::Value::parseJSON(argumentsJSON);
        RefPtr object = value ? value->asObject() : nullptr;
        if (object && object->getValue("tabId"_s) && object->getValue("tabId"_s)->type() != JSON::Value::Type::Null) {
            summitUIHaiku(requestedMethod == "sidePanel.setOptions"_s ? "sidePanel.setTabOptions"_s : "sidePanel.getTabOptions"_s, argumentsJSON, WTF::move(completion));
            return;
        }
    }
    // And tts, declarativeContent, system.* ... (WebExtensionContextAPINamespacesHaiku.cpp).
    if (isExtensionNamespaceMethodHaiku(requestedMethod)) {
        extensionNamespaceHaiku(requestedMethod, argumentsJSON, WTF::move(completion));
        return;
    }
    // Chrome's sidePanel (sidePanel.METHOD) shows its panel in the same sidebar.
    bool sidePanel = requestedMethod.startsWith("sidePanel."_s);
    auto method = sidePanel ? requestedMethod.substring(10) : requestedMethod;
    auto apiName = makeString(sidePanel ? "sidePanel."_s : "sidebarAction."_s, method, "()"_s);
    if (sidePanel) {
        static constexpr std::array methods { "open"_s, "close"_s, "toggle"_s, "isOpen"_s, "setOptions"_s, "getOptions"_s, "setPanelBehavior"_s, "getPanelBehavior"_s,
            "setPanelHaiku"_s /* setOptions' path */ };
        if (std::ranges::find(methods, method) == methods.end() || !hasPermission("sidePanel"_s)) {
            completion(toWebExtensionError(apiName, nullString(), "the extension has no sidePanel permission"_s));
            return;
        }
    } else {
        static constexpr std::array methods { "open"_s, "close"_s, "toggle"_s, "isOpen"_s, "setPanel"_s, "getPanel"_s, "setTitle"_s, "getTitle"_s };
        RefPtr manifest = protect(extension())->manifestObject();
        if (std::ranges::find(methods, method) == methods.end() || !manifest || !manifest->getObject("sidebar_action"_s)) {
            completion(toWebExtensionError(apiName, nullString(), "the extension has no sidebar_action"_s));
            return;
        }
    }
    RefPtr arguments = JSON::Value::parseJSON(argumentsJSON);
    RefPtr object = arguments ? arguments->asObject() : nullptr;
    if (!object) {
        completion(toWebExtensionError(apiName, "details"_s, "an object is expected"_s));
        return;
    }
    if (sidePanel && method == "setPanelBehavior"_s) {
        if (RefPtr value = object->getValue("openPanelOnActionClick"_s)) {
            auto opens = value->asBoolean();
            if (!opens) {
                completion(toWebExtensionError(apiName, "openPanelOnActionClick"_s, "a boolean is expected"_s));
                return;
            }
            if (m_state) {
                m_state->setBoolean(sidePanelOpensOnActionClickKey, *opens);
                writeStateToStorage();
            }
        }
        completion(String { "null"_s });
        return;
    }
    if (sidePanel && method == "getPanelBehavior"_s) {
        Ref behavior = JSON::Object::create();
        behavior->setBoolean("openPanelOnActionClick"_s, sidePanelOpensOnActionClickHaiku());
        completion(behavior->toJSONString());
        return;
    }
    if (sidePanel && method == "setOptions"_s) {
        // The panel (path) for the tab's window, or the front window's (the
        // browser keeps one sidebar a window); enabled: false closes it.
        RefPtr path = object->getValue("path"_s);
        if (path && path->asString().isNull()) {
            completion(toWebExtensionError(apiName, "path"_s, "a string is expected"_s));
            return;
        }
        if (path) {
            URL url { baseURL(), path->asString() };
            if (path->asString().isEmpty() || !url.isValid() || url.protocol() != baseURL().protocol() || url.host() != baseURL().host()) {
                completion(toWebExtensionError(apiName, "path"_s, "it is not a page of the extension"_s));
                return;
            }
        }
        RefPtr enabledValue = object->getValue("enabled"_s);
        auto enabled = enabledValue ? enabledValue->asBoolean() : std::optional<bool>(true);
        if (!enabled) {
            completion(toWebExtensionError(apiName, "enabled"_s, "a boolean is expected"_s));
            return;
        }
        Ref target = JSON::Object::create();
        if (RefPtr tabId = object->getValue("tabId"_s))
            target->setValue("tabId"_s, tabId.releaseNonNull());
        if (!path) {
            if (*enabled) {
                completion(String { "null"_s });
                return;
            }
            sidebarActionHaiku("sidePanel.close"_s, target->toJSONString(), WTF::move(completion));
            return;
        }
        Ref panel = JSON::Object::create();
        for (auto& entry : target.get())
            panel->setValue(entry.key, entry.value.copyRef());
        panel->setString("panel"_s, path->asString());
        // The sidebarAction command checks the page; then closing, if asked.
        sidebarActionHaiku("sidePanel.setPanelHaiku"_s, panel->toJSONString(),
            [this, protectedThis = Ref { *this }, close = !*enabled, target = target->toJSONString(), completion = WTF::move(completion)](std::expected<String, WebExtensionError>&& result) mutable {
                if (!result || !close) {
                    completion(WTF::move(result));
                    return;
                }
                sidebarActionHaiku("sidePanel.close"_s, target, WTF::move(completion));
            });
        return;
    }
    if (sidePanel && method == "getOptions"_s) {
        // Chrome's {enabled, path}: the panel of the tab's (or front) window,
        // relative to the extension.
        method = "getPanel"_s;
        completion = [baseURL = baseURL().string(), completion = WTF::move(completion)](std::expected<String, WebExtensionError>&& result) mutable {
            if (!result) {
                completion(WTF::move(result));
                return;
            }
            RefPtr value = JSON::Value::parseJSON(*result);
            auto url = value ? value->asString() : String();
            auto path = url.startsWith(baseURL) ? url.substring(baseURL.length()) : url;
            Ref options = JSON::Object::create();
            options->setBoolean("enabled"_s, !path.isEmpty());
            if (!path.isEmpty())
                options->setString("path"_s, path);
            completion(options->toJSONString());
        };
    }
    if (sidePanel && method == "setPanelHaiku"_s)
        method = "setPanel"_s;
    // A panel is a page of the extension (null resets it to the default).
    if (RefPtr panel = object->getValue("panel"_s); panel && panel->type() != JSON::Value::Type::Null) {
        URL url { baseURL(), panel->asString() };
        if (panel->asString().isEmpty() || !url.isValid() || url.protocol() != baseURL().protocol() || url.host() != baseURL().host()) {
            completion(toWebExtensionError(apiName, "panel"_s, "it is not a page of the extension"_s));
            return;
        }
        object->setString("panel"_s, url.string());
    }
    BMessage message(B_WEBKIT_BROWSER_COMMAND);
    if (message.AddUInt32("command", B_WEBKIT_BROWSER_SIDEBAR) != B_OK || message.AddString("method", makeUTF8CString(method).legacyCStringPointer()) != B_OK
        || message.AddString("arguments", makeUTF8CString(object->toJSONString()).legacyCStringPointer()) != B_OK) {
        completion(toWebExtensionError(apiName, nullString(), "out of memory"_s));
        return;
    }
    // The window named, or the window of the tab named (the browser keeps
    // one sidebar a window); otherwise the host's front window.
    RefPtr<WebExtensionWindow> window;
    if (auto windowId = object->getDouble("windowId"_s)) {
        auto identifier = toWebExtensionWindowIdentifier(*windowId);
        window = identifier ? getWindow(*identifier) : nullptr;
        if (!window) {
            completion(toWebExtensionError(apiName, "windowId"_s, "window not found"_s));
            return;
        }
    } else if (auto tabId = object->getDouble("tabId"_s)) {
        auto identifier = toWebExtensionTabIdentifier(*tabId);
        RefPtr tab = identifier ? getTab(*identifier) : nullptr;
        window = tab ? tab->window() : nullptr;
        if (!window) {
            completion(toWebExtensionError(apiName, "tabId"_s, "tab not found"_s));
            return;
        }
    }
    if (window && !addNativeBrowserCommandWindow(message, *window)) {
        completion(toWebExtensionError(apiName, nullString(), "the window is not available in the browser"_s));
        return;
    }
    sendNativeBrowserQueryHaiku(WTF::move(message), apiName, WTF::move(completion));
}

void WebExtensionContext::i18nDetectLanguageHaiku(const String& text, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    static constexpr auto apiName = "i18n.detectLanguage()"_s;
    // The detector reads at most 64 KiB; the host keeps the text's start.
    BMessage message(B_WEBKIT_BROWSER_COMMAND);
    if (message.AddUInt32("command", B_WEBKIT_BROWSER_DETECT_LANGUAGE) != B_OK
        || message.AddString("text", makeUTF8CString(text.left(65536)).legacyCStringPointer()) != B_OK) {
        completion(toWebExtensionError(apiName, nullString(), "out of memory"_s));
        return;
    }
    sendNativeBrowserQueryHaiku(WTF::move(message), apiName, WTF::move(completion));
}

void WebExtensionContext::searchQueryHaiku(const String& method, const String& argumentsJSON, std::optional<WebExtensionTabIdentifier> tabIdentifier, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    auto apiName = makeString("search."_s, method, "()"_s);
    static constexpr std::array methods { "query"_s, "search"_s, "get"_s };
    auto message = nativeNamespaceQueryHaiku(*this, B_WEBKIT_BROWSER_SEARCH, "search"_s, methods, method, argumentsJSON, apiName, completion);
    if (!message)
        return;
    if (tabIdentifier) {
        RefPtr tab = getTab(*tabIdentifier);
        if (!tab || !tab->isOpen() || !tab->extensionHasAccess()) {
            completion(toWebExtensionError(apiName, "tabId"_s, "tab not found"_s));
            return;
        }
        if (!addNativeBrowserCommandTab(*message, *tab)) {
            completion(toWebExtensionError(apiName, "tabId"_s, "the tab is not available in the browser"_s));
            return;
        }
    }
    sendNativeBrowserQueryHaiku(WTF::move(*message), apiName, WTF::move(completion));
}

// Firefox's browsingData with a container's cookieStoreId (Multi-Account
// Containers clears a container so): that store's data, removed here, as the
// browser knows nothing of the containers' data.
static void removeContainerDataHaiku(WebsiteDataStore& store, const JSON::Object& arguments, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    OptionSet<WebsiteDataType> types;
    if (RefPtr list = arguments.getArray("types"_s)) {
        for (auto& entry : *list) {
            auto type = entry->asString();
            if (type == "cookies"_s)
                types.add(WebsiteDataType::Cookies);
            else if (type == "cache"_s)
                types.add({ WebsiteDataType::DiskCache, WebsiteDataType::MemoryCache });
            else if (type == "localStorage"_s)
                types.add({ WebsiteDataType::LocalStorage, WebsiteDataType::SessionStorage });
            else if (type == "indexedDB"_s)
                types.add(WebsiteDataType::IndexedDBDatabases);
            else if (type == "serviceWorkers"_s)
                types.add(WebsiteDataType::ServiceWorkerRegistrations);
            else if (type == "cacheStorage"_s)
                types.add(WebsiteDataType::DOMCache);
        }
    }
    // Chrome's originTypes without unprotectedWeb: no web site's data.
    if (RefPtr originTypes = arguments.getObject("originTypes"_s); originTypes && !originTypes->getBoolean("unprotectedWeb"_s).value_or(false))
        types = { };
    if (!types) {
        completion(String { "null"_s });
        return;
    }
    auto hostsOf = [&](ASCIILiteral key) {
        HashSet<String> hosts;
        if (RefPtr list = arguments.getArray(key)) {
            for (auto& entry : *list)
                hosts.add(entry->asString());
        }
        return hosts;
    };
    auto hosts = hostsOf("hosts"_s);
    auto excluded = hostsOf("excludeHosts"_s);
    double since = arguments.getDouble("since"_s).value_or(0);
    if (hosts.isEmpty() && excluded.isEmpty()) {
        auto from = since > 0 ? WallTime::fromRawSeconds(since / 1000) : -WallTime::infinity();
        store.removeData(types, from, [completion = WTF::move(completion)]() mutable {
            completion(String { "null"_s });
        });
        return;
    }
    // A site's records are named by its registrable domain; a host matches
    // the record of its site.
    store.fetchData(types, { }, [store = Ref { store }, types, hosts = WTF::move(hosts), excluded = WTF::move(excluded), completion = WTF::move(completion)](Vector<WebsiteDataRecord>&& records) mutable {
        auto matches = [](const HashSet<String>& list, const String& site) {
            for (auto& host : list) {
                if (host == site || host.endsWith(makeString('.', site)))
                    return true;
            }
            return false;
        };
        records.removeAllMatching([&](auto& record) {
            return hosts.isEmpty() ? matches(excluded, record.displayName) : !matches(hosts, record.displayName);
        });
        store->removeData(types, records, [completion = WTF::move(completion)]() mutable {
            completion(String { "null"_s });
        });
    });
}

void WebExtensionContext::browsingDataQueryHaiku(const String& method, const String& argumentsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    auto apiName = makeString("browsingData."_s, method, "()"_s);
    static constexpr std::array methods { "remove"_s, "settings"_s };
    RefPtr value = JSON::Value::parseJSON(argumentsJSON);
    RefPtr arguments = value ? value->asObject() : nullptr;
    if (method == "remove"_s && arguments && arguments->getValue("cookieStoreId"_s)) {
        auto storeId = arguments->getString("cookieStoreId"_s);
        auto session = parseWebExtensionCookieStoreIdentifier(storeId);
        auto container = session ? webExtensionContainerIdentifier(*session) : std::nullopt;
        RefPtr controller = extensionController();
        if (!hasPermission("browsingData"_s) || !controller) {
            completion(toWebExtensionError(apiName, nullString(), "permission denied"_s));
            return;
        }
        if (container) {
            auto& containers = controller->nativeContainersHaiku();
            RefPtr store = containers ? containers->dataStore(*container) : nullptr;
            if (!store) {
                completion(toWebExtensionError(apiName, nullString(), makeString("Invalid cookieStoreId: "_s, storeId)));
                return;
            }
            removeContainerDataHaiku(*store, *arguments, WTF::move(completion));
            return;
        }
        if (!session || (*session != webExtensionDefaultCookieStoreSessionID() && *session != controller->configuration().defaultWebsiteDataStore().sessionID())) {
            completion(toWebExtensionError(apiName, nullString(), makeString("Invalid cookieStoreId: "_s, storeId)));
            return;
        }
        // The profile's own store: the browser's usual removal.
        arguments->remove("cookieStoreId"_s);
        if (auto message = nativeNamespaceQueryHaiku(*this, B_WEBKIT_BROWSER_BROWSING_DATA, "browsingData"_s, methods, method, arguments->toJSONString(), apiName, completion))
            sendNativeBrowserQueryHaiku(WTF::move(*message), apiName, WTF::move(completion));
        return;
    }
    if (auto message = nativeNamespaceQueryHaiku(*this, B_WEBKIT_BROWSER_BROWSING_DATA, "browsingData"_s, methods, method, argumentsJSON, apiName, completion))
        sendNativeBrowserQueryHaiku(WTF::move(*message), apiName, WTF::move(completion));
}

// The url, title and favIconUrl of closed tabs need the tabs permission or
// access to the site, as for open ones.
static void filterSessionTabHaiku(WebExtensionContext& context, JSON::Object& tab)
{
    if (context.hasPermission(WebExtensionPermission::tabs()) || context.hasPermission(URL { tab.getString("url"_s) }))
        return;
    tab.remove("url"_s);
    tab.remove("title"_s);
    tab.remove("favIconUrl"_s);
}

static void filterSessionHaiku(WebExtensionContext& context, JSON::Value& value)
{
    RefPtr session = value.asObject();
    if (!session)
        return;
    if (RefPtr tab = session->getObject("tab"_s))
        filterSessionTabHaiku(context, *tab);
    if (RefPtr window = session->getObject("window"_s)) {
        if (RefPtr tabs = window->getArray("tabs"_s)) {
            for (auto& tab : *tabs) {
                if (RefPtr object = tab->asObject())
                    filterSessionTabHaiku(context, *object);
            }
        }
    }
}

void WebExtensionContext::sessionsQueryHaiku(const String& method, const String& argumentsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    auto apiName = makeString("sessions."_s, method, "()"_s);
    static constexpr std::array methods { "getRecentlyClosed"_s, "restore"_s, "forget"_s };
    auto message = nativeNamespaceQueryHaiku(*this, B_WEBKIT_BROWSER_SESSIONS, "sessions"_s, methods, method, argumentsJSON, apiName, completion);
    if (!message)
        return;
    sendNativeBrowserQueryHaiku(WTF::move(*message), apiName, [this, protectedThis = Ref { *this }, completion = WTF::move(completion)](std::expected<String, WebExtensionError>&& result) mutable {
        RefPtr value = result ? JSON::Value::parseJSON(*result) : nullptr;
        if (!value) {
            completion(WTF::move(result));
            return;
        }
        if (RefPtr sessions = value->asArray()) {
            for (auto& session : *sessions)
                filterSessionHaiku(*this, session);
        } else
            filterSessionHaiku(*this, *value);
        completion(value->toJSONString());
    });
}

void WebExtensionContext::sessionsValueHaiku(uint8_t operation, std::optional<WebExtensionTabIdentifier> tabIdentifier, std::optional<WebExtensionWindowIdentifier> windowIdentifier, const String& key, const String& valueJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    // The operations of WebExtensionAPISessions::value().
    enum : uint8_t { Get, Set, Remove };
    static constexpr std::array names { "getTabValue()"_s, "setTabValue()"_s, "removeTabValue()"_s, "getWindowValue()"_s, "setWindowValue()"_s, "removeWindowValue()"_s };
    if (operation > Remove || tabIdentifier.has_value() == windowIdentifier.has_value() || !hasPermission("sessions"_s)) {
        completion(toWebExtensionError("sessions"_s, nullString(), "permission denied"_s));
        return;
    }
    auto apiName = makeString("sessions."_s, names[operation + (windowIdentifier ? 3 : 0)]);
    // Kept with the tab or window in the registry, by extension, and given to
    // the browser to keep with its session (TABS "sessionValue"): Firefox
    // keeps them across restarts, and Tree Style Tab keeps its tree in them.
    RefPtr controller = extensionController();
    auto registry = controller ? controller->nativeBrowserTabs() : nullptr;
    RefPtr<WebExtensionTab> tab;
    RefPtr<WebExtensionWindow> window;
    HashMap<String, HashMap<String, String>>* values = nullptr;
    if (tabIdentifier) {
        tab = getTab(*tabIdentifier);
        RefPtr page = tab && tab->extensionHasAccess() ? tab->nativePage() : nullptr;
        if (!page || !registry) {
            completion(toWebExtensionError(apiName, "tabId"_s, "tab not found"_s));
            return;
        }
        values = &registry->extras(page->identifier()).sessionValues;
    } else {
        window = getWindow(*windowIdentifier);
        auto native = window && window->extensionHasAccess() && registry ? registry->window(window->nativeWindowIdentifier()) : std::nullopt;
        if (!native) {
            completion(toWebExtensionError(apiName, "windowId"_s, "window not found"_s));
            return;
        }
        values = &registry->windowExtras(native->messenger).sessionValues;
    }
    auto extension = uniqueIdentifier();
    if (operation == Get) {
        auto entry = values->find(extension);
        completion(entry == values->end() ? String { } : entry->value.get(key));
        return;
    }
    if (operation == Set) {
        if (valueJSON.length() > 1024 * 1024) {
            completion(toWebExtensionError(apiName, "value"_s, "it is too large"_s));
            return;
        }
        auto& entries = values->ensure(extension, [] { return HashMap<String, String> { }; }).iterator->value;
        if (!entries.contains(key) && entries.size() >= 1024) {
            completion(toWebExtensionError(apiName, "key"_s, "too many values"_s));
            return;
        }
        entries.set(key, valueJSON);
    } else if (auto entry = values->find(extension); entry != values->end()) {
        entry->value.remove(key);
        if (entry->value.isEmpty())
            values->remove(entry);
    }
    Ref arguments = JSON::Object::create();
    arguments->setString("key"_s, key);
    if (operation == Set)
        arguments->setString("value"_s, valueJSON);
    else
        arguments->setValue("value"_s, JSON::Value::null());
    Vector<Ref<WebExtensionTab>> tabs;
    if (tab)
        tabs.append(tab.releaseNonNull());
    // A browser that cannot keep them still has them for this run.
    sendTabsBrowserCommandHaiku(*this, "sessionValue"_s, WTF::move(arguments), tabs, window.get(), apiName,
        [completion = WTF::move(completion)](std::expected<String, WebExtensionError>&&) mutable {
            completion(String { });
        });
}

// The outcomes of identity.launchWebAuthFlow in Chrome's words, which
// extensions compare and match (Claude in Chrome tells a page that loaded
// and waited from one that never loaded by them).
static constexpr auto authFlowInteractionRequired = "User interaction required."_s;
static constexpr auto authFlowPageLoadFailure = "Authorization page could not be loaded."_s;
static constexpr auto authFlowPageLoadTimedOut = "Authorization page load timed out."_s;
static constexpr auto authFlowUserRejected = "The user did not approve access."_s;

// From the extension's web process: the URL only names the sign-in page to open (the handler below checks the
// identity permission and that it is http or https), not anything the extension may act as.
void WebExtensionContext::identityLaunchWebAuthFlowHaiku(IPC::Untrusted<URL>&& untrustedURL, bool interactive, bool abortOnLoadForNonInteractive, std::optional<uint32_t> timeoutMsForNonInteractive, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    launchWebAuthFlowHaiku(WTF::move(untrustedURL).unsafeExtractWithoutValidation(IPC::UnvalidatedReason::RequestTarget), interactive, abortOnLoadForNonInteractive, timeoutMsForNonInteractive, WTF::move(completion));
}

void WebExtensionContext::launchWebAuthFlowHaiku(URL url, bool interactive, bool abortOnLoadForNonInteractive, std::optional<uint32_t> timeoutMsForNonInteractive, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    static constexpr auto apiName = "identity.launchWebAuthFlow()"_s;
    if (!hasPermission("identity"_s)) {
        completion(toWebExtensionError(apiName, nullString(), "permission denied"_s));
        return;
    }
    if (!url.protocolIsInHTTPFamily()) {
        completion(toWebExtensionError(apiName, "url"_s, "an http or https URL is expected"_s));
        return;
    }
    if (m_authFlowsHaiku.size() + m_hiddenAuthFlowsHaiku.size() >= 4) {
        completion(toWebExtensionError(apiName, nullString(), "too many sign-ins are in progress"_s));
        return;
    }
    // The background waits for the answer: it stays loaded meanwhile.
    completion = trackBackgroundTaskHaiku(WTF::move(completion));
    if (!interactive) {
        startHiddenAuthFlowHaiku(WTF::move(url), abortOnLoadForNonInteractive, timeoutMsForNonInteractive, WTF::move(completion));
        return;
    }
    RefPtr controller = extensionController();
    bool profileIsPrivate = controller && !controller->configuration().defaultWebsiteDataStore().isPersistent();
    BMessage message(B_WEBKIT_BROWSER_COMMAND);
    bool complete = message.AddUInt32("command", B_WEBKIT_BROWSER_OPEN_WINDOW) == B_OK
        && message.AddBool("focused", true) == B_OK
        && message.AddBool("private", profileIsPrivate) == B_OK
        && message.AddString("type", "popup") == B_OK
        && message.AddString("state", "normal") == B_OK
        && message.AddDouble("left", std::numeric_limits<double>::quiet_NaN()) == B_OK
        && message.AddDouble("top", std::numeric_limits<double>::quiet_NaN()) == B_OK
        && message.AddDouble("width", 520) == B_OK
        && message.AddDouble("height", 680) == B_OK
        && message.AddString("url", makeUTF8CString(url.string()).legacyCStringPointer()) == B_OK;
    if (!complete) {
        completion(toWebExtensionError(apiName, nullString(), "out of memory"_s));
        return;
    }
    sendNativeBrowserCommand(WTF::move(message), apiName, [this, protectedThis = Ref { *this }, completion = WTF::move(completion)](NativeBrowserCommandResult&& result) mutable {
        if (!result) {
            completion(makeUnexpected(result.error()));
            return;
        }
        RefPtr tab = result->isEmpty() ? nullptr : getOrCreateNativeTab(result->first());
        if (!tab) {
            completion(toWebExtensionError(apiName, nullString(), "the browser did not open the sign-in window"_s));
            return;
        }
        m_authFlowsHaiku.append({ result->first(), tab->identifier(), WTF::move(completion) });
    });
}

bool WebExtensionContext::completeAuthFlowHaiku(WebPageProxyIdentifier page, const URL& url)
{
    auto index = m_authFlowsHaiku.findIf([&](auto& flow) { return flow.page == page; });
    if (index == notFound)
        return false;
    if (!isAuthFlowRedirectHaiku(url))
        return false;
    auto flow = WTF::move(m_authFlowsHaiku[index].completion);
    m_authFlowsHaiku.removeAt(index);
    if (RefPtr tab = getTab(page)) {
        if (RefPtr window = tab->window())
            window->close([](auto&&) { });
    }
    if (flow)
        flow(url.string());
    return true;
}

void WebExtensionContext::failAuthFlowHaiku(WebExtensionTabIdentifier tab)
{
    auto index = m_authFlowsHaiku.findIf([&](auto& flow) { return flow.tab == tab; });
    if (index == notFound)
        return;
    auto flow = WTF::move(m_authFlowsHaiku[index].completion);
    m_authFlowsHaiku.removeAt(index);
    if (flow)
        flow(makeUnexpected(String { authFlowUserRejected }));
}

// A flow without interaction loads its page unseen, as Chrome does: a page
// of the browser's own profile (its cookies, and the user agent and process
// pool of its tabs), not shown anywhere and not a tab extensions can see.
// It succeeds when the page, its server or one of its scripts goes to the
// extension's redirect address. It fails with "User interaction required."
// once the page has loaded (abortOnLoadForNonInteractive, the default) or
// when timeoutMsForNonInteractive runs out after it loaded, with "...timed
// out." when it runs out before, and with "...could not be loaded." when a
// load of its main frame fails or is answered with an HTTP error, as in
// Chrome's WebAuthFlow. This is how Claude in Chrome signs in again after
// every start of the browser: its tokens live in storage.session, and it asks
// claude.ai with prompt=none, which redirects from a script once the page has
// loaded.
static bool traceAuthFlowHaiku()
{
    static bool enabled = getenv("SUMMIT_TRACE_EXTENSION_CONSOLE");
    return enabled;
}

class AuthFlowNavigationClientHaiku final : public API::NavigationClient {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(AuthFlowNavigationClientHaiku);
public:
    explicit AuthFlowNavigationClientHaiku(WebExtensionContext& context)
        : m_context(context) { }

private:
    void decidePolicyForNavigationAction(WebPageProxy& page, Ref<API::NavigationAction>&& action, Ref<WebFramePolicyListenerProxy>&& listener) final
    {
        RefPtr context = m_context.get();
        RefPtr targetFrame = action->targetFrame();
        if (!context || !targetFrame) {
            // No new windows from a page nobody sees.
            listener->ignore();
            return;
        }
        if (!targetFrame->isMainFrame()) {
            listener->use();
            return;
        }
        URL url = action->request().url();
        if (context->isAuthFlowRedirectHaiku(url)) {
            listener->ignore();
            if (traceAuthFlowHaiku())
                SAFE_FPRINTF(stderr, "Summit sign-in page: got to the redirect address\n");
            context->finishHiddenAuthFlowHaiku(page.identifier(), url.string());
            return;
        }
        // Web pages only: nothing is handed to other applications.
        if (!url.protocolIsInHTTPFamily() && !url.protocolIsAbout() && !url.protocolIsData() && !url.protocolIsBlob()) {
            listener->ignore();
            return;
        }
        m_noContent = false;
        context->hiddenAuthFlowNavigatesHaiku(page.identifier());
        // With policies, as a tab's navigations have them, an http address
        // that HTTPS-First upgraded goes back to http when https fails.
        Ref policies = page.configuration().defaultWebsitePolicies().copy();
        listener->use(policies.ptr());
    }

    void decidePolicyForNavigationResponse(WebPageProxy& page, Ref<API::NavigationResponse>&& navigationResponse, Ref<WebFramePolicyListenerProxy>&& listener) final
    {
        if (!navigationResponse->frame().isMainFrame()) {
            listener->use();
            return;
        }
        // As Chrome: an HTTP error is a failed load; 204 (no content) ends
        // the load without one.
        int status = navigationResponse->response().httpStatusCode();
        m_noContent = status == 204;
        if (status < 400) {
            listener->use();
            return;
        }
        listener->ignore();
        if (traceAuthFlowHaiku())
            SAFE_FPRINTF(stderr, "Summit sign-in page: %s answered %d\n", makeUTF8CString(navigationResponse->response().url().host()), status);
        if (RefPtr context = m_context.get())
            context->finishHiddenAuthFlowHaiku(page.identifier(), makeUnexpected(String { authFlowPageLoadFailure }));
    }

    void didFinishNavigation(WebPageProxy& page, API::Navigation*, API::Object*) final
    {
        if (traceAuthFlowHaiku())
            SAFE_FPRINTF(stderr, "Summit sign-in page: loaded %s\n", makeUTF8CString(URL { page.currentURL() }.host()));
        if (RefPtr context = m_context.get())
            context->hiddenAuthFlowLoadedHaiku(page.identifier());
    }

    void didFailProvisionalNavigationWithError(WebPageProxy& page, FrameInfoData&& frame, API::Navigation*, const URL&, const WebCore::ResourceError& error, API::Object*) final
    {
        failed(page, frame, error);
    }

    void didFailNavigationWithError(WebPageProxy& page, const FrameInfoData& frame, API::Navigation*, const URL&, const WebCore::ResourceError& error, API::Object*) final
    {
        failed(page, frame, error);
    }

    bool processDidTerminate(WebPageProxy& page, ProcessTerminationReason) final
    {
        if (RefPtr context = m_context.get())
            context->finishHiddenAuthFlowHaiku(page.identifier(), makeUnexpected(String { authFlowPageLoadFailure }));
        return true;
    }

    void failed(WebPageProxy& page, const FrameInfoData& frameInfo, const WebCore::ResourceError& error)
    {
        // As Chrome: any failed load of the main frame (a cancelled one too:
        // a redirect address answered above has already ended the flow), but
        // not one that a 204 answer ended: that page just stops loading.
        RefPtr frame = WebFrameProxy::webFrame(frameInfo.frameID);
        if (!frame || !frame->isMainFrame())
            return;
        RefPtr context = m_context.get();
        if (!context)
            return;
        if (m_noContent) {
            context->hiddenAuthFlowLoadedHaiku(page.identifier());
            return;
        }
        if (traceAuthFlowHaiku())
            SAFE_FPRINTF(stderr, "Summit sign-in page: the load failed (%s)\n", makeUTF8CString(makeString(error.domain(), ' ', error.errorCode(), error.isCancellation() ? ", cancelled"_s : ""_s)));
        context->finishHiddenAuthFlowHaiku(page.identifier(), makeUnexpected(String { authFlowPageLoadFailure }));
    }

    WeakPtr<WebExtensionContext> m_context;
    bool m_noContent { false };
};

bool WebExtensionContext::isAuthFlowRedirectHaiku(const URL& url) const
{
    // https://ID.chromiumapp.org/ (identity.getRedirectURL() of a Chrome
    // package), Firefox's https://HASH.extensions.allizom.org/ and its
    // loopback form http://127.0.0.1[:port]/mozoauth2/HASH (HASH: the SHA-1
    // of the add-on id), or a page of the extension itself, which Chrome
    // also accepts.
    if (!url.protocolIsInHTTPFamily())
        return isURLForThisExtension(url);
    auto host = url.host();
    if (equalIgnoringASCIICase(host, makeString(baseURL().host().convertToASCIILowercase(), ".chromiumapp.org"_s)))
        return true;
    auto hash = webExtensionFirefoxRedirectHash(uniqueIdentifier());
    if (equalIgnoringASCIICase(host, makeString(hash, ".extensions.allizom.org"_s)))
        return true;
    if (!url.protocolIs("http"_s) || host != "127.0.0.1"_s)
        return false;
    auto prefix = makeString("/mozoauth2/"_s, hash);
    auto path = url.path();
    return path == prefix || path.startsWith(makeString(prefix, '/'));
}

// identity.getAuthToken: Google's sign-in for the manifest's oauth2 client
// through the web flow (Brave's approach; Chrome asks its own Google account
// instead), tokens kept per extension until they expire or are removed.
// SUMMIT_IDENTITY_OAUTH_ENDPOINT replaces Google's authorization endpoint
// (tests use a local page that redirects with a token).
static constexpr auto googleAuthorizationEndpoint = "https://accounts.google.com/o/oauth2/v2/auth"_s;

static String formEncode(const String& value)
{
    StringBuilder result;
    auto utf8 = makeUTF8CString(value);
    for (auto byte : byteCast<uint8_t>(utf8.span())) {
        if (isASCIIAlphanumeric(byte) || byte == '-' || byte == '.' || byte == '_' || byte == '~')
            result.append(static_cast<char>(byte));
        else {
            result.append('%');
            result.append("0123456789ABCDEF"[byte >> 4]);
            result.append("0123456789ABCDEF"[byte & 0xF]);
        }
    }
    return result.toString();
}

static HashMap<String, String> fragmentParameters(const URL& url)
{
    HashMap<String, String> result;
    auto fragment = url.fragmentIdentifier();
    if (fragment.isEmpty())
        fragment = url.query();
    for (auto pair : fragment.split('&')) {
        auto separator = pair.find('=');
        auto name = separator == notFound ? pair : pair.left(separator);
        auto value = separator == notFound ? StringView() : pair.substring(separator + 1);
        auto decodedValue = PAL::decodeURLEscapeSequences(makeStringByReplacingAll(value.toString(), '+', ' '));
        result.set(PAL::decodeURLEscapeSequences(name.toString()), decodedValue);
    }
    return result;
}

void WebExtensionContext::identityGetAuthTokenHaiku(const String& detailsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    static constexpr auto apiName = "identity.getAuthToken()"_s;
    if (!hasPermission("identity"_s)) {
        completion(toWebExtensionError(apiName, nullString(), "permission denied"_s));
        return;
    }
    RefPtr manifest = protect(extension())->manifestObject();
    RefPtr oauth2 = manifest ? manifest->getObject("oauth2"_s) : nullptr;
    auto clientIdentifier = oauth2 ? oauth2->getString("client_id"_s) : String();
    if (clientIdentifier.isEmpty()) {
        completion(makeUnexpected(String { "Invalid OAuth2 Client ID."_s }));
        return;
    }
    RefPtr details = JSON::Value::parseJSON(detailsJSON);
    RefPtr detailsObject = details ? details->asObject() : nullptr;
    bool interactive = detailsObject ? detailsObject->getBoolean("interactive"_s).value_or(false) : false;
    RefPtr scopeArray = detailsObject ? detailsObject->getArray("scopes"_s) : nullptr;
    if (!scopeArray)
        scopeArray = oauth2->getArray("scopes"_s);
    Vector<String> scopes;
    if (scopeArray) {
        for (auto& scope : *scopeArray) {
            auto string = scope->asString();
            if (!string.isEmpty() && !scopes.contains(string))
                scopes.append(string);
        }
    }
    if (scopes.isEmpty()) {
        completion(makeUnexpected(String { "Invalid OAuth2 scopes."_s }));
        return;
    }
    std::ranges::sort(scopes, [](const String& a, const String& b) { return codePointCompareLessThan(a, b); });

    auto answer = [](const String& token, const Vector<String>& grantedScopes) {
        Ref object = JSON::Object::create();
        object->setString("token"_s, token);
        Ref array = JSON::Array::create();
        for (auto& scope : grantedScopes)
            array->pushString(scope);
        object->setArray("grantedScopes"_s, WTF::move(array));
        return object->toJSONString();
    };

    // A cached token that covers the scopes and lasts another minute.
    auto now = WallTime::now();
    m_authTokensHaiku.removeAllMatching([&](auto& entry) { return entry.expiry <= now + 1_min; });
    for (auto& entry : m_authTokensHaiku) {
        if (std::ranges::all_of(scopes, [&](auto& scope) { return entry.scopes.contains(scope); })) {
            completion(answer(entry.token, entry.scopes));
            return;
        }
    }

    auto endpoint = String::fromUTF8(getenv("SUMMIT_IDENTITY_OAUTH_ENDPOINT"));
    if (endpoint.isEmpty())
        endpoint = googleAuthorizationEndpoint;
    StringBuilder scopeString;
    for (auto& scope : scopes) {
        if (!scopeString.isEmpty())
            scopeString.append(' ');
        scopeString.append(scope);
    }
    auto redirect = makeString("https://"_s, baseURL().host().convertToASCIILowercase(), ".chromiumapp.org/"_s);
    URL url { makeString(endpoint, endpoint.contains('?') ? '&' : '?', "client_id="_s, formEncode(clientIdentifier),
        "&response_type=token&redirect_uri="_s, formEncode(redirect), "&scope="_s, formEncode(scopeString.toString()),
        interactive ? ""_s : "&prompt=none"_s) };
    if (!url.isValid() || !url.protocolIsInHTTPFamily()) {
        completion(toWebExtensionError(apiName, nullString(), "the authorization endpoint is invalid"_s));
        return;
    }
    launchWebAuthFlowHaiku(WTF::move(url), interactive, true, std::nullopt,
        [this, protectedThis = Ref { *this }, scopes = WTF::move(scopes), answer, completion = WTF::move(completion)](std::expected<String, WebExtensionError>&& result) mutable {
            if (!result) {
                // Chrome's words for a sign-in without interaction that needs it.
                completion(makeUnexpected(result.error() == authFlowInteractionRequired ? String { "OAuth2 not granted or revoked."_s } : result.error()));
                return;
            }
            auto parameters = fragmentParameters(URL { *result });
            if (auto error = parameters.get("error"_s); !error.isEmpty()) {
                if (error == "access_denied"_s)
                    completion(makeUnexpected(String { "The user did not approve access."_s }));
                else if (error == "interaction_required"_s || error == "login_required"_s || error == "consent_required"_s)
                    completion(makeUnexpected(String { "OAuth2 not granted or revoked."_s }));
                else
                    completion(makeUnexpected(makeString("OAuth2 request failed: "_s, error)));
                return;
            }
            auto token = parameters.get("access_token"_s);
            if (token.isEmpty()) {
                completion(makeUnexpected(String { "OAuth2 request failed: no access token."_s }));
                return;
            }
            Vector<String> granted = scopes;
            if (auto grantedString = parameters.get("scope"_s); !grantedString.isEmpty()) {
                granted.clear();
                for (auto scope : StringView(grantedString).split(' '))
                    granted.append(scope.toString());
                std::ranges::sort(granted, [](const String& a, const String& b) { return codePointCompareLessThan(a, b); });
            }
            auto lifetime = parseIntegerAllowingTrailingJunk<int64_t>(parameters.get("expires_in"_s)).value_or(3600);
            m_authTokensHaiku.append({ token, granted, WallTime::now() + Seconds { static_cast<double>(std::max<int64_t>(lifetime, 0)) } });
            completion(answer(token, granted));
        });
}

void WebExtensionContext::identityRemoveCachedAuthTokensHaiku(const String& token, CompletionHandler<void()>&& completion)
{
    if (token.isNull())
        m_authTokensHaiku.clear();
    else
        m_authTokensHaiku.removeAllMatching([&](auto& entry) { return entry.token == token; });
    completion();
}

void WebExtensionContext::startHiddenAuthFlowHaiku(URL&& url, bool abortOnLoad, std::optional<uint32_t> timeoutMilliseconds, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    RefPtr controller = extensionController();
    if (!controller) {
        completion(makeUnexpected(String { authFlowPageLoadFailure }));
        return;
    }
    Ref dataStore = controller->configuration().defaultWebsiteDataStore();
    // A tab of the same profile lends its process pool and user agent.
    RefPtr<WebPageProxy> tabPage;
    for (Ref page : controller->allPages()) {
        if (!page->isClosed() && page->configuration().requiredWebExtensionBaseURL().isEmpty() && &page->websiteDataStore() == dataStore.ptr()) {
            tabPage = page.ptr();
            break;
        }
    }
    Ref configuration = API::PageConfiguration::create();
    configuration->setWebsiteDataStore(dataStore.copyRef());
    if (tabPage)
        configuration->setProcessPool(Ref { tabPage->configuration().processPool() });
    else if (RefPtr relatedPage = relatedWebView())
        configuration->setProcessPool(Ref { relatedPage->configuration().processPool() });
    Ref preferences = configuration->preferences();
    applySummitWebPagePreferences(preferences);
    // Nothing is drawn; its timers run as a shown page's do.
    preferences->setAcceleratedCompositingEnabled(false);
    preferences->setForceCompositingMode(false);
    preferences->setThreadedScrollingEnabled(false);
    preferences->setHiddenPageDOMTimerThrottlingEnabled(false);
    preferences->setPageVisibilityBasedProcessSuppressionEnabled(false);

    Ref pageClient = WebView::createForExtensionBackground(WTF::move(configuration));
    RefPtr page = pageClient->page();
    if (!page) {
        pageClient->close();
        completion(makeUnexpected(String { authFlowPageLoadFailure }));
        return;
    }
    page->setNavigationClient(makeUniqueRef<AuthFlowNavigationClientHaiku>(*this));
    if (tabPage && !tabPage->customUserAgent().isEmpty())
        page->setCustomUserAgent(String { tabPage->customUserAgent() });
    auto identifier = page->identifier();
    m_hiddenAuthFlowsHaiku.append({ pageClient.copyRef(), identifier, abortOnLoad, false, 0, WTF::move(completion) });

    // Chrome's limits: at most a minute, a minute when none is given, and
    // none when the flow ends with the load and no timeout is given. That
    // flow, if its page never finishes loading, ends after five minutes here.
    static constexpr uint32_t longestMilliseconds = 60 * 1000;
    static constexpr uint32_t abortOnLoadMilliseconds = 5 * 60 * 1000;
    auto milliseconds = timeoutMilliseconds ? std::min(*timeoutMilliseconds, longestMilliseconds) : abortOnLoad ? abortOnLoadMilliseconds : longestMilliseconds;
    RunLoop::mainSingleton().dispatchAfter(Seconds::fromMilliseconds(milliseconds), [weakThis = WeakPtr { *this }, identifier] {
        RefPtr protectedThis = weakThis.get();
        if (!protectedThis)
            return;
        auto index = protectedThis->m_hiddenAuthFlowsHaiku.findIf([&](auto& flow) { return flow.page == identifier; });
        if (index == notFound)
            return;
        bool loaded = protectedThis->m_hiddenAuthFlowsHaiku[index].loaded;
        protectedThis->finishHiddenAuthFlowHaiku(identifier, makeUnexpected(String { loaded ? authFlowInteractionRequired : authFlowPageLoadTimedOut }));
    });
    page->loadRequest(WebCore::ResourceRequest { WTF::move(url) });
}

void WebExtensionContext::hiddenAuthFlowNavigatesHaiku(WebPageProxyIdentifier page)
{
    auto index = m_hiddenAuthFlowsHaiku.findIf([&](auto& flow) { return flow.page == page; });
    if (index != notFound)
        ++m_hiddenAuthFlowsHaiku[index].navigations;
}

void WebExtensionContext::hiddenAuthFlowLoadedHaiku(WebPageProxyIdentifier page)
{
    auto index = m_hiddenAuthFlowsHaiku.findIf([&](auto& flow) { return flow.page == page; });
    if (index == notFound)
        return;
    auto& flow = m_hiddenAuthFlowsHaiku[index];
    flow.loaded = true;
    if (!flow.abortOnLoad)
        return;
    // Chrome counts the page as loaded when its tab stops loading, which a
    // navigation the page started as it loaded (a script that sets
    // location.href, a form sent from onload) postpones. WebKit starts such a
    // navigation just after the load ends: give it that moment. A load it
    // starts is checked again when it ends; a navigation that loads nothing
    // (a new #fragment) only adds another moment.
    static constexpr auto navigationGrace = 250_ms;
    RunLoop::mainSingleton().dispatchAfter(navigationGrace, [weakThis = WeakPtr { *this }, page, navigations = flow.navigations] {
        RefPtr protectedThis = weakThis.get();
        if (!protectedThis)
            return;
        auto index = protectedThis->m_hiddenAuthFlowsHaiku.findIf([&](auto& flow) { return flow.page == page; });
        if (index == notFound)
            return;
        auto& flow = protectedThis->m_hiddenAuthFlowsHaiku[index];
        RefPtr webPage = flow.pageClient ? flow.pageClient->page() : nullptr;
        if (webPage && webPage->pageLoadState().isLoading())
            return;
        if (flow.navigations != navigations) {
            protectedThis->hiddenAuthFlowLoadedHaiku(page);
            return;
        }
        protectedThis->finishHiddenAuthFlowHaiku(page, makeUnexpected(String { authFlowInteractionRequired }));
    });
}

void WebExtensionContext::finishHiddenAuthFlowHaiku(WebPageProxyIdentifier page, std::expected<String, WebExtensionError>&& result)
{
    auto index = m_hiddenAuthFlowsHaiku.findIf([&](auto& flow) { return flow.page == page; });
    if (index == notFound)
        return;
    auto flow = WTF::move(m_hiddenAuthFlowsHaiku[index]);
    m_hiddenAuthFlowsHaiku.removeAt(index);
    // Its navigation client may be the caller: close the page afterwards.
    RunLoop::mainSingleton().dispatch([pageClient = WTF::move(flow.pageClient)] {
        pageClient->close();
    });
    if (flow.completion)
        flow.completion(WTF::move(result));
}

void WebExtensionContext::sendNativeBrowserQueryHaiku(BMessage&& message, const String& apiName, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    RefPtr controller = extensionController();
    auto commands = controller ? controller->nativeBrowserCommands() : nullptr;
    if (!isLoaded() || !commands) {
        RunLoop::mainSingleton().dispatch([apiName = apiName.isolatedCopy(), completion = WTF::move(completion)]() mutable {
            completion(toWebExtensionError(apiName, nullString(), "the extension is not loaded"_s));
        });
        return;
    }
    message.AddString("extension_identifier", makeUTF8CString(uniqueIdentifier()).legacyCStringPointer());
    message.AddString("extension_name", makeUTF8CString(protect(extension())->displayName()).legacyCStringPointer());
    auto loadIdentifier = privilegedIdentifier();
    commands->request(loadIdentifier.toUInt64(), WTF::move(message),
        [this, protectedThis = Ref { *this }, loadIdentifier, apiName, completion = WTF::move(completion)](BrowserCommandBrokerHaiku::Result&& result) mutable {
            if (!isLoaded() || !m_privilegedIdentifier || *m_privilegedIdentifier != loadIdentifier) {
                completion(toWebExtensionError(apiName, nullString(), "the extension is not loaded"_s));
                return;
            }
            if (result.status != B_OK) {
                completion(toWebExtensionError(apiName, nullString(), nativeBrowserCommandError(result)));
                return;
            }
            completion(WTF::move(result.data));
        });
}

bool WebExtensionContext::addNativeBrowserCommandTab(BMessage& message, const WebExtensionTab& tab, const char* viewField, const char* pageField) const
{
    RefPtr page = tab.nativePage();
    if (!page || !tab.isValid())
        return false;
#if !PLATFORM(HAIKU)
    // The embedder names a tab's view by its page.
    return message.AddMessenger(viewField, NativeBrowserTarget { page->identifier().toUInt64() }) == B_OK
        && message.AddUInt64(pageField, page->identifier().toUInt64()) == B_OK;
#else
    // Registered pages always belong to a native BWebKitView bridge.
    auto* client = static_cast<WebView*>(page->pageClient());
    if (!client || client->page() != page.get())
        return false;
    auto view = client->nativeView();
    if (!view.IsValid())
        return false;
    return message.AddMessenger(viewField, view) == B_OK
        && message.AddUInt64(pageField, page->identifier().toUInt64()) == B_OK;
#endif
}

bool WebExtensionContext::addNativeBrowserCommandWindow(BMessage& message, const WebExtensionWindow& window) const
{
    RefPtr controller = extensionController();
    if (!controller || !window.isValid())
        return false;
    auto state = controller->nativeBrowserTabs()->window(window.nativeWindowIdentifier());
    if (!state || !state->messenger.IsValid())
        return false;
    return message.AddMessenger("window", state->messenger) == B_OK
        && message.AddUInt64("window_identifier", state->identifier) == B_OK;
}

void WebExtensionContext::nativeBrowserTabsWillChange(const Vector<NativeBrowserTabState>&, const Vector<NativeBrowserTabState>& after)
{
    if (!isLoaded())
        return;
    RefPtr controller = extensionController();
    if (!controller)
        return;
    bool allowed = controller->configuration().defaultWebsiteDataStore().isPersistent() || hasAccessToPrivateData();

    HashSet<WebPageProxyIdentifier> remainingPages;
    HashSet<uint64_t> remainingWindows;
    for (auto& state : after) {
        remainingPages.add(state.page);
        remainingWindows.add(state.window);
    }
    // Report from the cached public identity. A dead native messenger or the
    // page close itself may already have pruned the wrapper objects.
    Vector<WebPageProxyIdentifier> removedPages;
    for (auto& entry : m_nativeTabEventIdentifiers) {
        if (!remainingPages.contains(entry.key))
            removedPages.append(entry.key);
    }
    auto registry = controller->nativeBrowserTabs();
    for (auto page : removedPages) {
        auto cached = m_nativeTabEventIdentifiers.find(page);
        auto identity = cached->value;
        // A view that another took the place of (BWebKitContext::SetBrowserTabReplaced):
        // tabs.onReplaced follows, not onRemoved. Its identity stays until then.
        if (auto replacement = registry->replacementOf(page); replacement && remainingPages.contains(*replacement))
            continue;
        m_nativeTabEventIdentifiers.remove(cached);
        bool windowIsClosing = false;
        for (auto& entry : m_nativeWindowEventIdentifiers) {
            if (entry.value == identity.second) {
                windowIsClosing = !remainingWindows.contains(entry.key);
                break;
            }
        }
        if (allowed)
            fireTabsRemovedEventIfNeeded(identity.first, identity.second, windowIsClosing ? WindowIsClosing::Yes : WindowIsClosing::No);
    }
}

void WebExtensionContext::nativeBrowserTabsDidChange(const Vector<NativeBrowserTabState>& before, const Vector<NativeBrowserTabState>& after)
{
    if (!isLoaded())
        return;
    RefPtr controller = extensionController();
    if (!controller)
        return;
    bool allowed = controller->configuration().defaultWebsiteDataStore().isPersistent() || hasAccessToPrivateData();

    // A page now in a tab that session rules name gets that tab's rules.
    if (!m_nativeDNRTabRules.isEmpty() && nativeDeclarativeNetRequestAllowed()) {
        for (Ref userContentController : userContentControllers())
            attachNativeDeclarativeNetRequestRules(userContentController);
    }

    HashMap<WebPageProxyIdentifier, size_t> previousIndexes;
    for (size_t index = 0; index < before.size(); ++index)
        previousIndexes.set(before[index].page, index);

    for (auto& state : after) {
        RefPtr tab = getOrCreateNativeTab(state.page);
        RefPtr window = getOrCreateNativeWindow(state.window);
        if (!tab || !window)
            continue;
        if (!tab->extensionHasAccess()) {
            // A private tab of an extension not allowed there: it never hears of it.
            m_nativeTabEventIdentifiers.remove(state.page);
            continue;
        }
        auto cached = m_nativeTabEventIdentifiers.find(state.page);
        bool unseen = cached == m_nativeTabEventIdentifiers.end();
        auto previousWindow = unseen ? window->identifier() : cached->value.second;
        m_nativeTabEventIdentifiers.set(state.page, std::pair { tab->identifier(), window->identifier() });
        if (!allowed)
            continue;
        if (unseen) {
            // The view that took another's place as the same tab: onReplaced.
            if (auto replaced = controller->nativeBrowserTabs()->replacedBy(state.page); replaced && !previousIndexes.contains(state.page)) {
                if (auto old = m_nativeTabEventIdentifiers.find(*replaced); old != m_nativeTabEventIdentifiers.end()) {
                    auto oldIdentifier = old->value.first;
                    m_nativeTabEventIdentifiers.remove(old);
                    fireTabsReplacedEventIfNeeded(oldIdentifier, tab->identifier());
                    continue;
                }
            }
            // A tab this context has not seen may still predate it (the context was loaded
            // after the tab opened). Only tabs absent from the previous registry are created;
            // reporting older ones made Dark Reader skip injecting into tabs it never styled.
            if (!previousIndexes.contains(state.page)) {
                fireTabsCreatedEventIfNeeded(tab->parameters());
                fireCreatedNavigationTargetEventIfNeededHaiku(*tab);
            }
            continue;
        }
        if (previousWindow != window->identifier()) {
            auto previous = previousIndexes.find(state.page);
            size_t oldIndex = previous != previousIndexes.end() ? before[previous->value].index : 0;
            fireTabsDetachedEventIfNeeded(tab->identifier(), previousWindow, oldIndex);
            fireTabsAttachedEventIfNeeded(tab->identifier(), window->identifier(), state.index);
        }
    }
    if (!allowed)
        return;

    for (auto& state : after) {
        if (!state.active)
            continue;
        std::optional<WebPageProxyIdentifier> previousActivePage;
        for (auto& old : before) {
            if (old.window == state.window && old.active) {
                previousActivePage = old.page;
                break;
            }
        }
        if (previousActivePage == state.page)
            continue;
        auto current = m_nativeTabEventIdentifiers.find(state.page);
        if (current == m_nativeTabEventIdentifiers.end())
            continue;
        auto previousIdentifier = WebExtensionTabConstants::NoneIdentifier;
        if (previousActivePage) {
            // A closed previous tab has just been reported as removed.
            auto previous = m_nativeTabEventIdentifiers.find(*previousActivePage);
            if (previous != m_nativeTabEventIdentifiers.end())
                previousIdentifier = previous->value.first;
        }
        fireTabsActivatedEventIfNeeded(previousIdentifier, current->value.first, current->value.second);
    }
}

bool WebExtensionContext::canDeliverNativeTabEvent(WebExtensionContextIdentifier loadIdentifier) const
{
    // The same context object can be unloaded and loaded again while background
    // content wakes, and private access can be withdrawn in the meantime.
    if (!isLoaded() || !m_privilegedIdentifier || *m_privilegedIdentifier != loadIdentifier)
        return false;
    RefPtr controller = extensionController();
    return controller && (controller->configuration().defaultWebsiteDataStore().isPersistent() || hasAccessToPrivateData());
}

void WebExtensionContext::fireTabsCreatedEventIfNeeded(const WebExtensionTabParameters& parameters)
{
    if (!isLoaded())
        return;
    constexpr auto type = WebExtensionEventListenerType::TabsOnCreated;
    wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [this, protectedThis = Ref { *this }, parameters, loadIdentifier = privilegedIdentifier()] {
        if (canDeliverNativeTabEvent(loadIdentifier))
            sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchTabsCreatedEvent(parameters));
    });
}

void WebExtensionContext::fireTabsDetachedEventIfNeeded(WebExtensionTabIdentifier tabIdentifier, WebExtensionWindowIdentifier oldWindowIdentifier, size_t oldIndex)
{
    if (!isLoaded())
        return;
    constexpr auto type = WebExtensionEventListenerType::TabsOnDetached;
    wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [this, protectedThis = Ref { *this }, tabIdentifier, oldWindowIdentifier, oldIndex, loadIdentifier = privilegedIdentifier()] {
        if (canDeliverNativeTabEvent(loadIdentifier))
            sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchTabsDetachedEvent(tabIdentifier, oldWindowIdentifier, oldIndex));
    });
}

void WebExtensionContext::fireTabsAttachedEventIfNeeded(WebExtensionTabIdentifier tabIdentifier, WebExtensionWindowIdentifier newWindowIdentifier, size_t newIndex)
{
    if (!isLoaded())
        return;
    constexpr auto type = WebExtensionEventListenerType::TabsOnAttached;
    wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [this, protectedThis = Ref { *this }, tabIdentifier, newWindowIdentifier, newIndex, loadIdentifier = privilegedIdentifier()] {
        if (canDeliverNativeTabEvent(loadIdentifier))
            sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchTabsAttachedEvent(tabIdentifier, newWindowIdentifier, newIndex));
    });
}

void WebExtensionContext::fireTabsActivatedEventIfNeeded(WebExtensionTabIdentifier previousActiveTabIdentifier, WebExtensionTabIdentifier newActiveTabIdentifier, WebExtensionWindowIdentifier windowIdentifier)
{
    if (!isLoaded())
        return;
    // A tab's own side panel options (sidePanel.setOptions({tabId})).
    if (hasPermission("sidePanel"_s)) {
        auto arguments = makeString("{\"previousTabId\":"_s, toWebAPI(previousActiveTabIdentifier), ",\"tabId\":"_s, toWebAPI(newActiveTabIdentifier), '}');
        summitUIHaiku("sidePanel.tabActivated"_s, arguments, [](std::expected<String, WebExtensionError>&&) { });
    }
    constexpr auto type = WebExtensionEventListenerType::TabsOnActivated;
    // The active tab is the window's highlighted tab too (Summit selects one
    // tab at a time): tabs.onHighlighted, as Chrome fires it on activation.
    constexpr auto highlightedType = WebExtensionEventListenerType::TabsOnHighlighted;
    wakeUpBackgroundContentIfNecessaryToFireEvents({ type, highlightedType }, [this, protectedThis = Ref { *this }, previousActiveTabIdentifier, newActiveTabIdentifier, windowIdentifier, loadIdentifier = privilegedIdentifier()] {
        if (!canDeliverNativeTabEvent(loadIdentifier))
            return;
        sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchTabsActivatedEvent(previousActiveTabIdentifier, newActiveTabIdentifier, windowIdentifier));
        sendToProcessesForEvent(highlightedType, Messages::WebExtensionContextProxy::DispatchTabsHighlightedEvent(Vector { newActiveTabIdentifier }, windowIdentifier));
    });
}

// tabs.onReplaced and webNavigation.onTabReplaced: one view took another's
// place as the same tab (an unloaded copy of it).
void WebExtensionContext::fireTabsReplacedEventIfNeeded(WebExtensionTabIdentifier replacedTabIdentifier, WebExtensionTabIdentifier newTabIdentifier)
{
    if (!isLoaded())
        return;
    EventListenerTypeSet types { WebExtensionEventListenerType::TabsOnReplaced, WebExtensionEventListenerType::WebNavigationOnTabReplaced };
    wakeUpBackgroundContentIfNecessaryToFireEvents(EventListenerTypeSet(types), [this, protectedThis = Ref { *this }, types, replacedTabIdentifier, newTabIdentifier, loadIdentifier = privilegedIdentifier()] {
        if (canDeliverNativeTabEvent(loadIdentifier))
            sendToProcessesForEvents(EventListenerTypeSet(types), Messages::WebExtensionContextProxy::DispatchTabsReplacedEvent(replacedTabIdentifier, newTabIdentifier));
    });
}

void WebExtensionContext::fireTabsRemovedEventIfNeeded(WebExtensionTabIdentifier tabIdentifier, WebExtensionWindowIdentifier windowIdentifier, WindowIsClosing windowIsClosing)
{
    // A sign-in window closed before it reached the redirect address.
    failAuthFlowHaiku(tabIdentifier);
    debuggerTabClosedHaiku(tabIdentifier);
    if (!isLoaded())
        return;
    constexpr auto type = WebExtensionEventListenerType::TabsOnRemoved;
    wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [this, protectedThis = Ref { *this }, tabIdentifier, windowIdentifier, windowIsClosing, loadIdentifier = privilegedIdentifier()] {
        if (canDeliverNativeTabEvent(loadIdentifier))
            sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchTabsRemovedEvent(tabIdentifier, windowIdentifier, windowIsClosing));
    });
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
