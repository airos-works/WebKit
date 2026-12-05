/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionContext.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "APINavigation.h"
#include "APIData.h"
#include "WebExtensionContextProxyMessages.h"
#include "WebExtensionDevToolsInspectorHaiku.h"
#include "WebExtensionTab.h"
#include "WebExtensionUtilities.h"
#include "WebExtensionWindow.h"
#include "WebFrameProxy.h"
#include "WebPageProxy.h"
#include "WebProcessProxy.h"
#include "WebKitContext.h"
#include <WebCore/SecurityOriginData.h>
#include <wtf/HashSet.h>
#include <wtf/JSONValues.h>
#include <wtf/text/Base64.h>
#include <wtf/text/MakeString.h>

namespace WebKit {

// Extensions' developer tools in Summit's own tools window (#106).
//
// When the host opens its developer tools for a tab, it asks for a hidden
// view of each loaded extension's devtools_page (BWebKitContext::
// CreateExtensionDevToolsPages); each view is registered here before it loads
// as an inspector background page of the tab, so its web process offers it
// the devtools namespace (WebExtensionAPINamespace::isPropertyAllowed) and
// devtools.inspectedWindow.tabId. devtools.panels.create() gives the panel an
// identifier and asks the host (a DEVTOOLS browser command) to add a tab
// to the tools window; the host makes the panel's view with
// CreateExtensionDevToolsPanel, registered as an inspector page of the same
// tab. The tools window reports what extensions hear about
// (DevToolsExtensionEvent): panels shown and hidden, navigations, finished
// requests, its theme and the Elements selection.
//
// inspectedWindow.eval, network.getHAR and panels.openResource are answered
// by the tools window too: it evaluates through its inspector session (as
// its console does), and has the Network panel's requests. What needs the
// page's inspector beyond that (eval in a content script's world, the page's
// resources and their content, reload's user agent and script) goes through
// a frontend of the tools' own (WebExtensionDevToolsInspectorHaiku.h).
//
// Sidebar panes (panels.elements/sources.createSidebarPane) and status bar
// buttons are the tools window's too; a pane's page (setPage) is made as a
// panel's is, under the pane's identifier. Panels, panes and buttons are
// told apart by their identifiers alone.

// Panel identifiers are unique across extensions: the host names a panel by
// its identifier alone.
static uint64_t nextDevToolsPanelHaiku()
{
    static uint64_t next = 0;
    return ++next;
}

static String devToolsJSONStringHaiku(const String& value)
{
    Ref array = JSON::Array::create();
    array->pushString(value);
    auto text = array->toJSONString();
    return text.substring(1, text.length() - 2);
}

URL WebExtensionContext::devToolsPageURLHaiku() const
{
    RefPtr manifest = protect(extension())->manifestObject();
    auto path = manifest ? manifest->getString("devtools_page"_s) : String();
    if (path.isEmpty())
        return { };
    URL url { baseURL(), path };
    if (!url.isValid() || url.protocol() != baseURL().protocol() || url.host() != baseURL().host())
        return { };
    return url;
}

bool WebExtensionContext::addDevToolsPageHaiku(WebPageProxy& page, WebPageProxy& inspected, uint64_t tools, uint64_t panel, const String& theme)
{
    ASSERT(RunLoop::isMain());
    if (!isLoaded() || !tools)
        return false;
    // The tab as this extension knows it; a private tab of an extension not
    // allowed there has none.
    RefPtr tab = getOrCreateNativeTab(inspected.identifier());
    if (!tab || !tab->extensionHasAccess())
        return false;
    RefPtr window = tab->window();
    auto tabIdentifier = tab->identifier();
    auto windowIdentifier = window ? std::optional(window->identifier()) : std::nullopt;
    auto themeName = theme == "dark"_s ? "dark"_s : "light"_s;
    m_devToolsPagesHaiku.set(page, DevToolsPageHaiku { WeakPtr { inspected }, tools, panel, themeName });
    auto themeJSON = devToolsJSONStringHaiku(themeName);
    // The page may be in its process already; it is also named in the
    // parameters of any process it moves to (inspectorPageIdentifiers()).
    page.forEachWebContentProcess([&](auto& process, auto pageIdentifier) {
        if (panel)
            process.send(Messages::WebExtensionContextProxy::AddInspectorPageIdentifier(pageIdentifier, tabIdentifier, windowIdentifier), identifier());
        else
            process.send(Messages::WebExtensionContextProxy::AddInspectorBackgroundPageIdentifier(pageIdentifier, tabIdentifier, windowIdentifier), identifier());
        process.send(Messages::WebExtensionContextProxy::DispatchDevToolsEventHaiku(WebExtensionEventListenerType::DevToolsPanelsOnThemeChanged,
            tabIdentifier, 0, themeJSON, std::nullopt), identifier());
    });
    if (panel) {
        // The panel's page is made; what create() left for it is not needed.
        m_devToolsPanelsHaiku.remove(panel);
    }
    return true;
}

static Vector<WebExtensionContext::PageIdentifierTuple> devToolsPageIdentifiersHaiku(const WebExtensionContext& context,
    const WeakHashMap<WebPageProxy, WebExtensionContext::DevToolsPageHaiku>& pages, bool panels)
{
    Vector<WebExtensionContext::PageIdentifierTuple> result;
    for (auto pair : pages) {
        Ref page = pair.key;
        auto& entry = pair.value;
        if ((entry.panel != 0) != panels)
            continue;
        RefPtr inspected = entry.inspected.get();
        RefPtr tab = inspected ? context.getOrCreateNativeTab(inspected->identifier()) : nullptr;
        if (!tab)
            continue;
        RefPtr window = tab->window();
        result.append({ page->webPageIDInMainFrameProcess(), tab->identifier(), window ? std::optional(window->identifier()) : std::nullopt });
    }
    return result;
}

Vector<WebExtensionContext::PageIdentifierTuple> WebExtensionContext::inspectorBackgroundPageIdentifiers() const
{
    return devToolsPageIdentifiersHaiku(*this, m_devToolsPagesHaiku, false);
}

Vector<WebExtensionContext::PageIdentifierTuple> WebExtensionContext::inspectorPageIdentifiers() const
{
    return devToolsPageIdentifiersHaiku(*this, m_devToolsPagesHaiku, true);
}

std::optional<WebExtensionContext::DevToolsPanelHaiku> WebExtensionContext::devToolsPanelHaiku(uint64_t panel) const
{
    auto found = m_devToolsPanelsHaiku.find(panel);
    if (found == m_devToolsPanelsHaiku.end() || !found->value.inspected)
        return std::nullopt;
    return found->value;
}

// An image of the extension's (a panel's or button's icon), as base64 for the
// tools window; empty when there is none.
static String devToolsIconHaiku(WebExtension& extension, const String& path)
{
    if (path.isEmpty())
        return { };
    auto data = extension.resourceDataForPath(path, WebExtension::CacheResult::No, WebExtension::SuppressNotFoundErrors::Yes);
    if (!data)
        return { };
    return base64EncodeToString(data.value()->span());
}

// eval's answer when it cannot run: {exceptionInfo: {isError, code, description}}.
static String devToolsJSONExceptionHaiku(ASCIILiteral code, const String& description)
{
    Ref information = JSON::Object::create();
    information->setBoolean("isError"_s, true);
    information->setString("code"_s, code);
    information->setString("description"_s, description);
    information->setArray("details"_s, JSON::Array::create());
    Ref answer = JSON::Object::create();
    answer->setObject("exceptionInfo"_s, WTF::move(information));
    return answer->toJSONString();
}

// The inspector's resource types as the devtools API names them.
static String devToolsResourceTypeHaiku(const String& type)
{
    if (type.isEmpty() || type == "Other"_s)
        return "other"_s;
    return type.convertToASCIILowercase();
}

static void devToolsResourcesHaiku(JSON::Object& tree, JSON::Array& resources)
{
    RefPtr frame = tree.getObject("frame"_s);
    auto frameId = frame ? frame->getString("id"_s) : String();
    if (frame) {
        Ref document = JSON::Object::create();
        document->setString("url"_s, frame->getString("url"_s));
        document->setString("type"_s, "document"_s);
        document->setString("frameId"_s, frameId);
        resources.pushObject(WTF::move(document));
    }
    if (RefPtr list = tree.getArray("resources"_s)) {
        for (Ref item : *list) {
            RefPtr resource = item->asObject();
            // The frame's document is listed once, as the frame's.
            if (!resource || resource->getString("url"_s).isEmpty() || (frame && resource->getString("url"_s) == frame->getString("url"_s)))
                continue;
            Ref entry = JSON::Object::create();
            entry->setString("url"_s, resource->getString("url"_s));
            entry->setString("type"_s, devToolsResourceTypeHaiku(resource->getString("type"_s)));
            entry->setString("frameId"_s, frameId);
            resources.pushObject(WTF::move(entry));
        }
    }
    if (RefPtr children = tree.getArray("childFrames"_s)) {
        for (Ref child : *children) {
            if (RefPtr childTree = child->asObject())
                devToolsResourcesHaiku(*childTree, resources);
        }
    }
}

void WebExtensionContext::devToolsHaiku(WebPageProxyIdentifier caller, const String& method, const String& argumentsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    auto apiName = makeString("devtools."_s, method, "()"_s);
    // The calling page must be one of this extension's tools pages.
    std::optional<DevToolsPageHaiku> registration;
    for (auto pair : m_devToolsPagesHaiku) {
        if (pair.key.identifier() == caller) {
            registration = pair.value;
            break;
        }
    }
    RefPtr inspected = registration ? registration->inspected.get() : nullptr;
    if (!registration || !inspected || inspected->isClosed()) {
        completion(toWebExtensionError(apiName, nullString(), "the developer tools are not open for a tab"_s));
        return;
    }
    RefPtr tab = getOrCreateNativeTab(inspected->identifier());
    if (!tab || !tab->extensionHasAccess()) {
        completion(toWebExtensionError(apiName, nullString(), "the inspected tab is not available"_s));
        return;
    }
    RefPtr arguments = JSON::Value::parseJSON(argumentsJSON);
    RefPtr object = arguments ? arguments->asObject() : nullptr;
    if (!object) {
        completion(toWebExtensionError(apiName, nullString(), "the arguments are not an object"_s));
        return;
    }

    auto tools = registration->tools;
    if (method == "inspectedWindow.reload"_s) {
        // userAgent: until the tools close; injectedScript: in each frame of
        // this load, before the page's own scripts.
        OptionSet<WebCore::ReloadOption> options;
        if (object->getBoolean("ignoreCache"_s).value_or(false))
            options.add(WebCore::ReloadOption::FromOrigin);
        devToolsInspectorPrepareReloadHaiku(*this, tools, *inspected, object->getString("userAgent"_s), object->getString("injectedScript"_s));
        inspected->reload(options);
        completion(String { "null"_s });
        return;
    }
    if (method == "inspectedWindow.getResources"_s) {
        // Every frame's document and the resources the page holds.
        devToolsInspectorCommandHaiku(*this, tools, *inspected, "Page.getResourceTree"_s, JSON::Object::create(),
            [completion = WTF::move(completion), apiName](DevToolsInspectorAnswerHaiku&& answer) mutable {
                RefPtr tree = answer ? answer.value()->getObject("frameTree"_s) : nullptr;
                if (!tree) {
                    completion(toWebExtensionError(apiName, nullString(), answer ? String { "the page has no frames"_s } : answer.error()));
                    return;
                }
                Ref resources = JSON::Array::create();
                devToolsResourcesHaiku(*tree, resources);
                completion(resources->toJSONString());
            });
        return;
    }
    if (method == "resource.getContent"_s) {
        auto url = object->getString("url"_s);
        auto frameId = object->getString("frameId"_s);
        auto getContent = [this, protectedThis = Ref { *this }, tools, inspected, url, apiName](String frameId, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion) {
            Ref parameters = JSON::Object::create();
            parameters->setString("frameId"_s, frameId);
            parameters->setString("url"_s, url);
            devToolsInspectorCommandHaiku(*this, tools, *inspected, "Page.getResourceContent"_s, WTF::move(parameters),
                [completion = WTF::move(completion), apiName](DevToolsInspectorAnswerHaiku&& answer) mutable {
                    if (!answer) {
                        completion(toWebExtensionError(apiName, nullString(), answer.error()));
                        return;
                    }
                    Ref result = JSON::Object::create();
                    result->setString("content"_s, answer.value()->getString("content"_s));
                    result->setString("encoding"_s, answer.value()->getBoolean("base64Encoded"_s).value_or(false) ? "base64"_s : emptyString());
                    completion(result->toJSONString());
                });
        };
        if (!frameId.isEmpty()) {
            getContent(frameId, WTF::move(completion));
            return;
        }
        // A resource of onResourceAdded: its frame is the one that has it (the main frame's first).
        devToolsInspectorCommandHaiku(*this, tools, *inspected, "Page.getResourceTree"_s, JSON::Object::create(),
            [getContent = WTF::move(getContent), url, completion = WTF::move(completion)](DevToolsInspectorAnswerHaiku&& answer) mutable {
                RefPtr tree = answer ? answer.value()->getObject("frameTree"_s) : nullptr;
                Ref resources = JSON::Array::create();
                if (tree)
                    devToolsResourcesHaiku(*tree, resources);
                String frameId;
                for (Ref item : resources.get()) {
                    RefPtr resource = item->asObject();
                    if (resource && resource->getString("url"_s) == url) {
                        frameId = resource->getString("frameId"_s);
                        break;
                    }
                }
                if (frameId.isEmpty() && tree) {
                    if (RefPtr frame = tree->getObject("frame"_s))
                        frameId = frame->getString("id"_s);
                }
                getContent(frameId, WTF::move(completion));
            });
        return;
    }
    if (method == "resource.setContent"_s) {
        // A style sheet's text can change (the CSS agent's); other resources cannot here.
        auto url = object->getString("url"_s);
        auto content = object->getString("content"_s);
        bool commit = object->getBoolean("commit"_s).value_or(false);
        if (object->getString("type"_s) != "stylesheet"_s) {
            Ref error = JSON::Object::create();
            error->setBoolean("isError"_s, true);
            error->setString("code"_s, "E_NOTSUPPORTED"_s);
            error->setString("description"_s, "Summit can change the content of style sheets only"_s);
            error->setArray("details"_s, JSON::Array::create());
            completion(error->toJSONString());
            return;
        }
        Ref description = JSON::Object::create();
        description->setString("url"_s, url);
        description->setString("type"_s, "stylesheet"_s);
        description->setString("frameId"_s, object->getString("frameId"_s));
        devToolsInspectorCommandHaiku(*this, tools, *inspected, "CSS.enable"_s, JSON::Object::create(), [](DevToolsInspectorAnswerHaiku&&) { });
        devToolsInspectorCommandHaiku(*this, tools, *inspected, "CSS.getAllStyleSheets"_s, JSON::Object::create(),
            [this, protectedThis = Ref { *this }, tools, inspected, url, content, commit, description = WTF::move(description), apiName, completion = WTF::move(completion)](DevToolsInspectorAnswerHaiku&& answer) mutable {
                RefPtr headers = answer ? answer.value()->getArray("headers"_s) : nullptr;
                String sheet;
                if (headers) {
                    for (Ref item : *headers) {
                        RefPtr header = item->asObject();
                        if (header && header->getString("sourceURL"_s) == url) {
                            sheet = header->getString("styleSheetId"_s);
                            break;
                        }
                    }
                }
                if (sheet.isEmpty()) {
                    completion(toWebExtensionError(apiName, nullString(), "the page has no style sheet with that address"_s));
                    return;
                }
                Ref parameters = JSON::Object::create();
                parameters->setString("styleSheetId"_s, sheet);
                parameters->setString("text"_s, content);
                // Twice: the first change of a sheet the memory cache shares with
                // the document goes to the cached copy (seen on air/OS: the page
                // kept its style until a second change or a reload).
                Ref first = JSON::Object::create();
                first->setString("styleSheetId"_s, sheet);
                first->setString("text"_s, content);
                devToolsInspectorCommandHaiku(*this, tools, *inspected, "CSS.setStyleSheetText"_s, WTF::move(first), [](DevToolsInspectorAnswerHaiku&&) { });
                devToolsInspectorCommandHaiku(*this, tools, *inspected, "CSS.setStyleSheetText"_s, WTF::move(parameters),
                    [this, protectedThis, tools, content, commit, description = WTF::move(description), apiName, completion = WTF::move(completion)](DevToolsInspectorAnswerHaiku&& answer) mutable {
                        if (!answer) {
                            completion(toWebExtensionError(apiName, nullString(), answer.error()));
                            return;
                        }
                        if (commit) {
                            // onResourceContentCommitted, in the tools' pages.
                            Ref event = JSON::Object::create();
                            event->setString("event"_s, "resource-committed"_s);
                            event->setObject("resource"_s, WTF::move(description));
                            event->setString("content"_s, content);
                            devToolsEventHaiku(tools, "resource-event"_s, event->toJSONString(), 0);
                        }
                        completion(String { "null"_s });
                    });
            });
        return;
    }
    if (method == "inspectedWindow.eval"_s) {
        // In a content script's world: the extension's own (useContentScriptContext),
        // or that of the extension whose origin contextSecurityOrigin is (or the
        // page's own world for the page's origin).
        auto origin = object->getString("contextSecurityOrigin"_s);
        bool inContentScript = object->getBoolean("useContentScriptContext"_s).value_or(false);
        if (!origin.isEmpty() || inContentScript) {
            String worldName;
            bool found = false;
            if (!origin.isEmpty()) {
                URL originURL { origin };
                if (RefPtr controller = extensionController()) {
                    for (Ref context : controller->extensionContexts()) {
                        if (originURL.protocol() == context->baseURL().protocol() && originURL.host() == context->baseURL().host()) {
                            worldName = makeString("WebExtension-"_s, context->uniqueIdentifier());
                            found = true;
                        }
                    }
                }
                if (!found && WebCore::SecurityOriginData::fromURL(originURL) == WebCore::SecurityOriginData::fromURL(URL { inspected->currentURL() }))
                    found = true;
                if (!found) {
                    completion(devToolsJSONExceptionHaiku("E_NOTFOUND"_s, makeString("No script context has the origin "_s, origin)));
                    return;
                }
            } else
                worldName = makeString("WebExtension-"_s, uniqueIdentifier());
            devToolsInspectorEvaluateHaiku(*this, tools, *inspected, object->getString("expression"_s), worldName, object->getString("frameURL"_s),
                [completion = WTF::move(completion)](String&& answer) mutable {
                    completion(WTF::move(answer));
                });
            return;
        }
    }

    BMessage message(B_WEBKIT_BROWSER_COMMAND);
    message.AddUInt32("command", B_WEBKIT_BROWSER_DEVTOOLS);
    message.AddString("method", makeUTF8CString(method).legacyCStringPointer());
    message.AddUInt64("tools", registration->tools);
    // The inspected tab's view: the host finds its window, and the tools.
    if (!addNativeBrowserCommandTab(message, *tab)) {
        completion(toWebExtensionError(apiName, nullString(), "the inspected tab is not available"_s));
        return;
    }

    if (method == "panels.create"_s) {
        auto pagePath = object->getString("pagePath"_s);
        URL url { baseURL(), pagePath };
        if (pagePath.isEmpty() || !url.isValid() || url.protocol() != baseURL().protocol() || url.host() != baseURL().host()) {
            completion(toWebExtensionError(apiName, "pagePath"_s, "it is not a page of the extension"_s));
            return;
        }
        auto iconPath = object->getString("iconPath"_s);
        URL iconURL = iconPath.isEmpty() ? URL { } : URL { baseURL(), iconPath };
        // The tab's icon: the image's bytes (the host has no access to the extension's files).
        if (auto icon = devToolsIconHaiku(protect(extension()), iconPath); !icon.isEmpty())
            object->setString("icon"_s, icon);
        auto panel = nextDevToolsPanelHaiku();
        // The devtools_page's theme goes to the panel's page too.
        m_devToolsPanelsHaiku.set(panel, DevToolsPanelHaiku { registration->tools, WeakPtr { *inspected }, url, registration->theme });
        object->setString("url"_s, url.string());
        if (iconURL.isValid())
            object->setString("iconURL"_s, iconURL.string());
        object->setDouble("panel"_s, static_cast<double>(panel));
        message.AddUInt64("panel", panel);
        message.AddString("arguments", makeUTF8CString(object->toJSONString()).legacyCStringPointer());
        sendNativeBrowserQueryHaiku(WTF::move(message), apiName, [this, protectedThis = Ref { *this }, panel, completion = WTF::move(completion)](std::expected<String, WebExtensionError>&& result) mutable {
            if (!result) {
                m_devToolsPanelsHaiku.remove(panel);
                completion(std::unexpected(result.error()));
                return;
            }
            Ref answer = JSON::Object::create();
            answer->setDouble("panel"_s, static_cast<double>(panel));
            completion(answer->toJSONString());
        });
        return;
    }

    if (method == "panels.createSidebarPane"_s) {
        auto pane = nextDevToolsPanelHaiku();
        object->setDouble("pane"_s, static_cast<double>(pane));
        message.AddString("arguments", makeUTF8CString(object->toJSONString()).legacyCStringPointer());
        sendNativeBrowserQueryHaiku(WTF::move(message), apiName, [pane, completion = WTF::move(completion)](std::expected<String, WebExtensionError>&& result) mutable {
            if (!result) {
                completion(std::unexpected(result.error()));
                return;
            }
            Ref answer = JSON::Object::create();
            answer->setDouble("pane"_s, static_cast<double>(pane));
            completion(answer->toJSONString());
        });
        return;
    }
    if (method == "sidebar.setPage"_s) {
        // The pane's page is made as a panel's is (CreateExtensionDevToolsPanel with the pane's identifier).
        auto pagePath = object->getString("pagePath"_s);
        URL url { baseURL(), pagePath };
        auto pane = static_cast<uint64_t>(object->getDouble("pane"_s).value_or(0));
        if (!pane || pagePath.isEmpty() || !url.isValid() || url.protocol() != baseURL().protocol() || url.host() != baseURL().host()) {
            completion(toWebExtensionError(apiName, "path"_s, "it is not a page of the extension"_s));
            return;
        }
        m_devToolsPanelsHaiku.set(pane, DevToolsPanelHaiku { tools, WeakPtr { *inspected }, url, registration->theme });
        message.AddString("arguments", makeUTF8CString(object->toJSONString()).legacyCStringPointer());
        sendNativeBrowserQueryHaiku(WTF::move(message), apiName, [this, protectedThis = Ref { *this }, pane, completion = WTF::move(completion)](std::expected<String, WebExtensionError>&& result) mutable {
            if (!result)
                m_devToolsPanelsHaiku.remove(pane);
            completion(WTF::move(result));
        });
        return;
    }
    if (method == "panels.createStatusBarButton"_s || method == "button.update"_s) {
        if (auto icon = devToolsIconHaiku(protect(extension()), object->getString("iconPath"_s)); !icon.isEmpty())
            object->setString("icon"_s, icon);
    }
    if (method == "inspectedWindow.eval"_s || method == "network.getHAR"_s || method == "network.getContent"_s || method == "panels.openResource"_s || method == "sidebar.setObject"_s
        || method == "sidebar.setExpression"_s || method == "sidebar.setHeight"_s || method == "panels.createStatusBarButton"_s || method == "button.update"_s
        || method == "panels.setOpenResourceHandler"_s) {
        message.AddString("arguments", makeUTF8CString(object->toJSONString()).legacyCStringPointer());
        sendNativeBrowserQueryHaiku(WTF::move(message), apiName, WTF::move(completion));
        return;
    }

    completion(toWebExtensionError(apiName, nullString(), "it is not implemented"_s));
}

void WebExtensionContext::devToolsEventHaiku(uint64_t tools, const String& event, const String& argumentJSON, uint64_t panel)
{
    ASSERT(RunLoop::isMain());
    if (!tools)
        return;
    if (event == "closed"_s) {
        // The tools' own inspector session ends (once, for all extensions).
        devToolsInspectorClosedHaiku(tools);
        return;
    }
    if (!isLoaded())
        return;
    std::optional<WebExtensionEventListenerType> type;
    String argument = argumentJSON;
    // The tools' other events travel as onResourceAdded's, with {event}
    // (WebExtensionContextProxy::dispatchDevToolsEventHaiku).
    auto carried = [&](ASCIILiteral name, RefPtr<JSON::Object>&& fields) {
        Ref object = fields ? fields.releaseNonNull() : JSON::Object::create();
        object->setString("event"_s, name);
        argument = object->toJSONString();
        type = WebExtensionEventListenerType::DevToolsInspectedWindowOnResourceAdded;
    };
    RefPtr argumentValue = argumentJSON.isEmpty() ? nullptr : JSON::Value::parseJSON(argumentJSON);
    RefPtr argumentObject = argumentValue ? argumentValue->asObject() : nullptr;
    if (event == "panel-shown"_s)
        type = WebExtensionEventListenerType::DevToolsExtensionPanelOnShown;
    else if (event == "panel-hidden"_s)
        type = WebExtensionEventListenerType::DevToolsExtensionPanelOnHidden;
    else if (event == "sidebar-shown"_s)
        type = WebExtensionEventListenerType::DevToolsExtensionSidebarPaneOnShown;
    else if (event == "sidebar-hidden"_s)
        type = WebExtensionEventListenerType::DevToolsExtensionSidebarPaneOnHidden;
    else if (event == "search"_s)
        type = WebExtensionEventListenerType::DevToolsExtensionPanelOnSearch;
    else if (event == "button-clicked"_s) {
        type = WebExtensionEventListenerType::DevToolsExtensionPanelOnSearch;
        argument = "{\"clicked\":true}"_s;
    } else if (event == "navigated"_s)
        type = WebExtensionEventListenerType::DevToolsNetworkOnNavigated;
    else if (event == "request-finished"_s)
        type = WebExtensionEventListenerType::DevToolsNetworkOnRequestFinished;
    else if (event == "theme"_s)
        type = WebExtensionEventListenerType::DevToolsPanelsOnThemeChanged;
    else if (event == "selection-changed"_s)
        type = WebExtensionEventListenerType::DevToolsElementsPanelOnSelectionChanged;
    else if (event == "profiling-started"_s || event == "profiling-stopped"_s)
        carried(event == "profiling-started"_s ? "profiling-started"_s : "profiling-stopped"_s, nullptr);
    else if (event == "open-resource"_s)
        carried("open-resource"_s, WTF::move(argumentObject));
    else if (event == "resource-event"_s)
        type = WebExtensionEventListenerType::DevToolsInspectedWindowOnResourceAdded;
    if (!type)
        return;
    // Panels' and panes' events go only to the extension that has them.
    bool forPanel = *type == WebExtensionEventListenerType::DevToolsExtensionPanelOnShown || *type == WebExtensionEventListenerType::DevToolsExtensionPanelOnHidden
        || *type == WebExtensionEventListenerType::DevToolsExtensionSidebarPaneOnShown || *type == WebExtensionEventListenerType::DevToolsExtensionSidebarPaneOnHidden
        || *type == WebExtensionEventListenerType::DevToolsExtensionPanelOnSearch;
    RefPtr<WebPageProxy> inspected;
    std::optional<WebCore::FrameIdentifier> frame;
    HashSet<Ref<WebProcessProxy>> processes;
    for (auto pair : m_devToolsPagesHaiku) {
        Ref page = pair.key;
        auto& entry = pair.value;
        if (entry.tools != tools || page->isClosed())
            continue;
        if (!inspected)
            inspected = entry.inspected.get();
        if (forPanel && panel && entry.panel == panel) {
            if (RefPtr mainFrame = page->mainFrame())
                frame = mainFrame->frameID();
        }
        processes.add(Ref { page->legacyMainFrameProcess() });
    }
    // A panel without a page here (a pane without setPage, a button) is
    // found by the web processes, which know whose it is.
    if (!inspected || processes.isEmpty())
        return;
    if (forPanel && !frame && (*type == WebExtensionEventListenerType::DevToolsExtensionPanelOnShown || *type == WebExtensionEventListenerType::DevToolsExtensionPanelOnHidden))
        return;
    RefPtr tab = getOrCreateNativeTab(inspected->identifier());
    if (!tab)
        return;
    auto tabIdentifier = tab->identifier();
    auto send = [&](WebExtensionEventListenerType eventType, const String& json) {
        for (auto& process : processes)
            process->send(Messages::WebExtensionContextProxy::DispatchDevToolsEventHaiku(eventType, tabIdentifier, panel, json, frame), identifier());
    };
    send(*type, argument);
    // inspectedWindow.onResourceAdded: a finished request for a document,
    // script, style sheet, image, font or media (the HAR entry's _resourceType).
    if (event == "request-finished"_s && argumentObject) {
        auto resourceType = argumentObject->getString("_resourceType"_s);
        RefPtr request = argumentObject->getObject("request"_s);
        bool listed = resourceType == "document"_s || resourceType == "script"_s || resourceType == "stylesheet"_s
            || resourceType == "image"_s || resourceType == "font"_s || resourceType == "media"_s;
        if (request && listed) {
            Ref resource = JSON::Object::create();
            resource->setString("url"_s, request->getString("url"_s));
            resource->setString("type"_s, resourceType);
            Ref added = JSON::Object::create();
            added->setString("event"_s, "resource-added"_s);
            added->setObject("resource"_s, WTF::move(resource));
            send(WebExtensionEventListenerType::DevToolsInspectedWindowOnResourceAdded, added->toJSONString());
        }
    }
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
