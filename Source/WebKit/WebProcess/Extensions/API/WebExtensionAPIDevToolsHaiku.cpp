/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIDevToolsHaiku.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionString.h"
#include "JSWebExtensionWrapper.h"
#include "MessageSenderInlines.h"
#include "WebExtensionAPIDevToolsResourceHaiku.h"
#include "WebExtensionAPINamespace.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionEventListenerType.h"
#include "WebExtensionUtilities.h"
#include "WebFrame.h"
#include "WebPage.h"
#include "WebProcess.h"
#include <JavaScriptCore/JSObjectRef.h>
#include <cmath>
#include <wtf/JSONValues.h>

namespace WebKit {

// Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/devtools
// and https://developer.chrome.com/docs/extensions/reference/api/devtools

void sendDevToolsRequestHaiku(WebExtensionContextProxy& context, WebPageProxyIdentifier page, const String& method, const String& argumentsJSON, Ref<WebExtensionCallbackHandler>&& callback)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DevToolsHaiku(page, method, argumentsJSON),
        [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            if (result->isEmpty() || *result == "null"_s) {
                callback->call();
                return;
            }
            auto context = callback->globalContext();
            Protected<JSValueRef> value(context, fromJSON(context, JSON::Value::parseJSON(*result)));
            callback->call(value.get());
        }, context.identifier());
}

WebExtensionAPIDevToolsInspectedWindowHaiku& WebExtensionAPIDevToolsHaiku::inspectedWindow()
{
    if (!m_inspectedWindow)
        m_inspectedWindow = WebExtensionAPIDevToolsInspectedWindowHaiku::create(*this);
    return *m_inspectedWindow;
}

WebExtensionAPIDevToolsNetworkHaiku& WebExtensionAPIDevToolsHaiku::network()
{
    if (!m_network)
        m_network = WebExtensionAPIDevToolsNetworkHaiku::create(*this);
    return *m_network;
}

WebExtensionAPIDevToolsPanelsHaiku& WebExtensionAPIDevToolsHaiku::panels()
{
    if (!m_panels)
        m_panels = WebExtensionAPIDevToolsPanelsHaiku::create(*this);
    return *m_panels;
}

WebExtensionAPIDevToolsRecorderHaiku& WebExtensionAPIDevToolsHaiku::recorder()
{
    if (!m_recorder)
        m_recorder = WebExtensionAPIDevToolsRecorderHaiku::create(*this);
    return *m_recorder;
}

WebExtensionAPIDevToolsPerformanceHaiku& WebExtensionAPIDevToolsHaiku::performance()
{
    if (!m_performance)
        m_performance = WebExtensionAPIDevToolsPerformanceHaiku::create(*this);
    return *m_performance;
}

// A request whose answer does not matter (what fails is logged by the UI process).
static void postDevToolsRequestHaiku(WebExtensionContextProxy& context, WebPageProxyIdentifier page, const String& method, const String& argumentsJSON)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DevToolsHaiku(page, method, argumentsJSON),
        [](std::expected<String, WebExtensionError>&&) { }, context.identifier());
}

// Resource objects for the resources the UI process describes ({url, type, frameId}).
static Ref<WebExtensionAPIDevToolsResourceHaiku> devToolsResourceHaiku(WebExtensionAPIObject& parent, const JSON::Object& description)
{
    Ref resource = WebExtensionAPIDevToolsResourceHaiku::create(parent);
    resource->setDetails(description.getString("url"_s), description.getString("type"_s), description.getString("frameId"_s));
    return resource;
}

// inspectedWindow

void WebExtensionAPIDevToolsInspectedWindowHaiku::eval(WebPageProxyIdentifier page, const String& expression, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/devtools/inspectedWindow/eval
    Ref arguments = JSON::Object::create();
    arguments->setString("expression"_s, expression);
    if (RefPtr object = options ? options->asObject() : nullptr) {
        for (auto key : { "frameURL"_s, "scriptExecutionContext"_s, "contextSecurityOrigin"_s }) {
            if (RefPtr value = object->getValue(key); value && value->type() != JSON::Value::Type::Null) {
                if (value->type() != JSON::Value::Type::String) {
                    exception = toErrorString(nullString(), key, "a string is expected"_s);
                    return;
                }
                arguments->setString(key, value->asString());
            }
        }
        if (RefPtr value = object->getValue("useContentScriptContext"_s); value && value->asBoolean().value_or(false))
            arguments->setBoolean("useContentScriptContext"_s, true);
    } else if (options && options->type() != JSON::Value::Type::Null) {
        exception = toErrorString(nullString(), "options"_s, "an object is expected"_s);
        return;
    }
    // The answer is {result} or {exceptionInfo}: a callback gets (result,
    // exceptionInfo), the promise [result, exceptionInfo].
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DevToolsHaiku(page, "inspectedWindow.eval"_s, arguments->toJSONString()),
        [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            auto context = callback->globalContext();
            RefPtr<JSON::Object> answer;
            if (result) {
                if (RefPtr value = JSON::Value::parseJSON(*result))
                    answer = value->asObject();
            }
            if (!answer) {
                answer = JSON::Object::create();
                Ref information = JSON::Object::create();
                information->setBoolean("isError"_s, true);
                information->setString("code"_s, "E_FAILED"_s);
                information->setString("description"_s, result ? "the developer tools gave no answer"_s : result.error());
                answer->setObject("exceptionInfo"_s, WTF::move(information));
            }
            RefPtr resultValue = answer->getValue("result"_s);
            RefPtr information = answer->getObject("exceptionInfo"_s);
            Protected<JSValueRef> first(context, information || !resultValue ? JSValueMakeUndefined(context) : fromJSON(context, resultValue));
            Protected<JSValueRef> second(context, information ? fromJSON(context, information) : JSValueMakeUndefined(context));
            if (callback->settlesPromise()) {
                Protected<JSValueRef> pair(context, fromArray(context, { first, second }));
                callback->call(pair.get());
            } else
                callback->call(first.get(), second.get());
        }, extensionContext().identifier());
}

void WebExtensionAPIDevToolsInspectedWindowHaiku::reload(WebPageProxyIdentifier page, RefPtr<JSON::Value> options, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/devtools/inspectedWindow/reload
    Ref arguments = JSON::Object::create();
    if (RefPtr object = options ? options->asObject() : nullptr) {
        if (RefPtr value = object->getValue("ignoreCache"_s); value && value->type() != JSON::Value::Type::Null) {
            if (!value->asBoolean()) {
                exception = toErrorString(nullString(), "ignoreCache"_s, "a boolean is expected"_s);
                return;
            }
            arguments->setBoolean("ignoreCache"_s, *value->asBoolean());
        }
        for (auto key : { "userAgent"_s, "injectedScript"_s }) {
            if (RefPtr value = object->getValue(key); value && value->type() != JSON::Value::Type::Null) {
                if (value->type() != JSON::Value::Type::String) {
                    exception = toErrorString(nullString(), key, "a string is expected"_s);
                    return;
                }
                arguments->setString(key, value->asString());
            }
        }
    } else if (options && options->type() != JSON::Value::Type::Null) {
        exception = toErrorString(nullString(), "options"_s, "an object is expected"_s);
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DevToolsHaiku(page, "inspectedWindow.reload"_s, arguments->toJSONString()),
        [](std::expected<String, WebExtensionError>&&) { }, extensionContext().identifier());
}

void WebExtensionAPIDevToolsInspectedWindowHaiku::getResources(WebPageProxyIdentifier page, Ref<WebExtensionCallbackHandler>&& callback)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/devtools/inspectedWindow#method-getResources
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DevToolsHaiku(page, "inspectedWindow.getResources"_s, "{}"_s),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            RefPtr value = JSON::Value::parseJSON(*result);
            RefPtr list = value ? value->asArray() : nullptr;
            auto context = callback->globalContext();
            Vector<Protected<JSValueRef>> resources;
            if (list) {
                for (Ref item : *list) {
                    if (RefPtr description = item->asObject())
                        resources.append(Protected<JSValueRef>(context, toJS(context, devToolsResourceHaiku(protectedThis.get(), *description).ptr())));
                }
            }
            Protected<JSValueRef> array(context, fromArray(context, WTF::move(resources)));
            callback->call(array.get());
        }, extensionContext().identifier());
}

WebExtensionAPIEvent& WebExtensionAPIDevToolsInspectedWindowHaiku::onResourceAdded()
{
    if (!m_onResourceAdded)
        m_onResourceAdded = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DevToolsInspectedWindowOnResourceAdded);
    return *m_onResourceAdded;
}

WebExtensionAPIEvent& WebExtensionAPIDevToolsInspectedWindowHaiku::onResourceContentCommitted()
{
    // The listener type is onResourceAdded's: both come with the tools' resource events.
    if (!m_onResourceContentCommitted)
        m_onResourceContentCommitted = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DevToolsInspectedWindowOnResourceAdded);
    return *m_onResourceContentCommitted;
}

// Resource

void WebExtensionAPIDevToolsResourceHaiku::getContent(WebPageProxyIdentifier page, Ref<WebExtensionCallbackHandler>&& callback)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/devtools/inspectedWindow#method-getContent
    Ref arguments = JSON::Object::create();
    arguments->setString("url"_s, m_url);
    arguments->setString("type"_s, m_type);
    arguments->setString("frameId"_s, m_frameId);
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DevToolsHaiku(page, "resource.getContent"_s, arguments->toJSONString()),
        [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            RefPtr value = JSON::Value::parseJSON(*result);
            RefPtr answer = value ? value->asObject() : nullptr;
            auto context = callback->globalContext();
            // callback(content, encoding): encoding is "base64" or empty.
            Protected<JSValueRef> content(context, toJSValueRef(context, answer ? answer->getString("content"_s) : String()));
            Protected<JSValueRef> encoding(context, toJSValueRef(context, answer ? answer->getString("encoding"_s) : String()));
            if (callback->settlesPromise())
                callback->call(content.get());
            else
                callback->call(content.get(), encoding.get());
        }, extensionContext().identifier());
}

void WebExtensionAPIDevToolsResourceHaiku::setContent(WebPageProxyIdentifier page, const String& content, bool commit, Ref<WebExtensionCallbackHandler>&& callback, String&)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/devtools/inspectedWindow#method-setContent
    Ref arguments = JSON::Object::create();
    arguments->setString("url"_s, m_url);
    arguments->setString("type"_s, m_type);
    arguments->setString("frameId"_s, m_frameId);
    arguments->setString("content"_s, content);
    arguments->setBoolean("commit"_s, commit);
    // The callback gets an error object ({code, description, details}) when it fails, else nothing.
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DevToolsHaiku(page, "resource.setContent"_s, arguments->toJSONString()),
        [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            auto context = callback->globalContext();
            if (!result) {
                Ref error = JSON::Object::create();
                error->setBoolean("isError"_s, true);
                error->setString("code"_s, "E_FAILED"_s);
                error->setString("description"_s, result.error());
                error->setArray("details"_s, JSON::Array::create());
                Protected<JSValueRef> value(context, fromJSON(context, error.ptr()));
                callback->call(value.get());
                return;
            }
            RefPtr value = JSON::Value::parseJSON(*result);
            RefPtr answer = value ? value->asObject() : nullptr;
            if (answer && answer->getBoolean("isError"_s).value_or(false)) {
                Protected<JSValueRef> error(context, fromJSON(context, answer));
                callback->call(error.get());
                return;
            }
            callback->call();
        }, extensionContext().identifier());
}

double WebExtensionAPIDevToolsInspectedWindowHaiku::tabId(WebPage& page)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/devtools/inspectedWindow/tabId
    auto tab = extensionContext().tabIdentifier(page);
    return toWebAPI(tab ? *tab : WebExtensionTabConstants::NoneIdentifier);
}

// network

void WebExtensionAPIDevToolsNetworkHaiku::getHAR(WebPageProxyIdentifier page, Ref<WebExtensionCallbackHandler>&& callback)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/devtools/network/getHAR
    sendDevToolsRequestHaiku(extensionContext(), page, "network.getHAR"_s, "{}"_s, WTF::move(callback));
}

WebExtensionAPIEvent& WebExtensionAPIDevToolsNetworkHaiku::onNavigated()
{
    if (!m_onNavigated)
        m_onNavigated = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DevToolsNetworkOnNavigated);
    return *m_onNavigated;
}

WebExtensionAPIEvent& WebExtensionAPIDevToolsNetworkHaiku::onRequestFinished()
{
    if (!m_onRequestFinished)
        m_onRequestFinished = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DevToolsNetworkOnRequestFinished);
    return *m_onRequestFinished;
}

// panels

void WebExtensionAPIDevToolsPanelsHaiku::createPanel(WebPageProxyIdentifier page, const String& title, const String& iconPath, const String& pagePath, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/devtools/panels/create
    if (title.isEmpty()) {
        exception = toErrorString(nullString(), "title"_s, "it cannot be empty"_s);
        return;
    }
    if (pagePath.isEmpty()) {
        exception = toErrorString(nullString(), "pagePath"_s, "it cannot be empty"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    arguments->setString("title"_s, title);
    arguments->setString("iconPath"_s, iconPath);
    arguments->setString("pagePath"_s, pagePath);
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DevToolsHaiku(page, "panels.create"_s, arguments->toJSONString()),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            RefPtr answer = JSON::Value::parseJSON(*result);
            RefPtr object = answer ? answer->asObject() : nullptr;
            auto identifier = object ? object->getDouble("panel"_s) : std::nullopt;
            if (!identifier || *identifier <= 0) {
                callback->reportError("the developer tools did not add the panel"_s);
                return;
            }
            Ref panel = WebExtensionAPIDevToolsExtensionPanelHaiku::create(protectedThis.get());
            panel->setIdentifier(static_cast<uint64_t>(*identifier));
            protectedThis->m_extensionPanels.set(static_cast<uint64_t>(*identifier), panel);
            callback->call(toJS(callback->globalContext(), panel.ptr()));
        }, extensionContext().identifier());
}

void WebExtensionAPIDevToolsPanelsHaiku::openResource(WebPageProxyIdentifier page, const String& url, double lineNumber, double columnNumber, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/devtools/panels#method-openResource
    if (url.isEmpty()) {
        exception = toErrorString(nullString(), "url"_s, "it cannot be empty"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    arguments->setString("url"_s, url);
    arguments->setDouble("lineNumber"_s, std::isfinite(lineNumber) ? lineNumber : 0);
    arguments->setDouble("columnNumber"_s, std::isfinite(columnNumber) ? columnNumber : 0);
    sendDevToolsRequestHaiku(extensionContext(), page, "panels.openResource"_s, arguments->toJSONString(), WTF::move(callback));
}

String WebExtensionAPIDevToolsPanelsHaiku::themeName(WebPage& page)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/devtools/panels/themeName
    return extensionContext().devToolsThemeHaiku(page);
}

void WebExtensionAPIDevToolsPanelsHaiku::setOpenResourceHandler(WebPageProxyIdentifier page, Ref<WebExtensionCallbackHandler>&& callback)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/devtools/panels#method-setOpenResourceHandler
    // No function (a promise's handler): the handler is removed.
    bool set = !callback->settlesPromise();
    m_openResourceHandler = set ? RefPtr { callback.ptr() } : nullptr;
    Ref arguments = JSON::Object::create();
    arguments->setBoolean("set"_s, set);
    postDevToolsRequestHaiku(extensionContext(), page, "panels.setOpenResourceHandler"_s, arguments->toJSONString());
    if (!set)
        callback->call();
}

void WebExtensionAPIDevToolsPanelsHaiku::setThemeChangeHandler(WebPageProxyIdentifier, Ref<WebExtensionCallbackHandler>&& callback)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/devtools/panels#method-setThemeChangeHandler
    bool set = !callback->settlesPromise();
    m_themeChangeHandler = set ? RefPtr { callback.ptr() } : nullptr;
    if (!set)
        callback->call();
}

WebExtensionAPIDevToolsElementsPanelHaiku& WebExtensionAPIDevToolsPanelsHaiku::sources()
{
    if (!m_sources) {
        m_sources = WebExtensionAPIDevToolsElementsPanelHaiku::create(*this);
        m_sources->setSources();
    }
    return *m_sources;
}

WebExtensionAPIEvent& WebExtensionAPIDevToolsPanelsHaiku::onThemeChanged()
{
    if (!m_onThemeChanged)
        m_onThemeChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DevToolsPanelsOnThemeChanged);
    return *m_onThemeChanged;
}

WebExtensionAPIDevToolsElementsPanelHaiku& WebExtensionAPIDevToolsPanelsHaiku::elements()
{
    if (!m_elements)
        m_elements = WebExtensionAPIDevToolsElementsPanelHaiku::create(*this);
    return *m_elements;
}

RefPtr<WebExtensionAPIDevToolsButtonHaiku> WebExtensionAPIDevToolsExtensionPanelHaiku::createStatusBarButton(WebPageProxyIdentifier page, const String& iconPath,
    const String& tooltipText, bool disabled, String& exception)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/devtools/panels#method-createStatusBarButton
    Ref arguments = JSON::Object::create();
    arguments->setString("iconPath"_s, iconPath);
    if (!tooltipText.isNull())
        arguments->setString("tooltipText"_s, tooltipText);
    arguments->setBoolean("disabled"_s, disabled);
    if (!m_identifier) {
        exception = toErrorString(nullString(), nullString(), "the panel was not added"_s);
        return nullptr;
    }
    // The button's identifier is the panel's with a number of its own: unique
    // in the tools window without asking the UI process.
    uint64_t identifier = (m_identifier << 20) | ++m_nextButton;
    arguments->setDouble("panel"_s, static_cast<double>(m_identifier));
    arguments->setDouble("button"_s, static_cast<double>(identifier));
    Ref button = WebExtensionAPIDevToolsButtonHaiku::create(*this);
    button->setIdentifier(identifier);
    m_buttons.set(identifier, button);
    postDevToolsRequestHaiku(extensionContext(), page, "panels.createStatusBarButton"_s, arguments->toJSONString());
    return button;
}

WebExtensionAPIEvent& WebExtensionAPIDevToolsExtensionPanelHaiku::onSearch()
{
    if (!m_onSearch)
        m_onSearch = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DevToolsExtensionPanelOnSearch);
    return *m_onSearch;
}

// Button

void WebExtensionAPIDevToolsButtonHaiku::update(WebPageProxyIdentifier page, const String& iconPath, const String& tooltipText, bool disabled, String&)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/devtools/panels#method-update
    // Null and omitted strings keep what the button has; disabled is false when omitted.
    Ref arguments = JSON::Object::create();
    if (!iconPath.isNull())
        arguments->setString("iconPath"_s, iconPath);
    if (!tooltipText.isNull())
        arguments->setString("tooltipText"_s, tooltipText);
    arguments->setBoolean("disabled"_s, disabled);
    arguments->setDouble("button"_s, static_cast<double>(m_identifier));
    postDevToolsRequestHaiku(extensionContext(), page, "button.update"_s, arguments->toJSONString());
}

WebExtensionAPIEvent& WebExtensionAPIDevToolsButtonHaiku::onClicked()
{
    // The listener type is the panel's onSearch: both come from the tools' bar.
    if (!m_onClicked)
        m_onClicked = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DevToolsExtensionPanelOnSearch);
    return *m_onClicked;
}

// Sidebar panes

void WebExtensionAPIDevToolsElementsPanelHaiku::createSidebarPane(WebPageProxyIdentifier page, const String& title, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/devtools/panels#method-createSidebarPane
    if (title.isEmpty()) {
        exception = toErrorString(nullString(), "title"_s, "it cannot be empty"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    arguments->setString("title"_s, title);
    arguments->setString("panel"_s, m_sources ? "sources"_s : "elements"_s);
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DevToolsHaiku(page, "panels.createSidebarPane"_s, arguments->toJSONString()),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            RefPtr answer = JSON::Value::parseJSON(*result);
            RefPtr object = answer ? answer->asObject() : nullptr;
            auto identifier = object ? object->getDouble("pane"_s) : std::nullopt;
            if (!identifier || *identifier <= 0) {
                callback->reportError("the developer tools did not add the pane"_s);
                return;
            }
            Ref pane = WebExtensionAPIDevToolsExtensionSidebarPaneHaiku::create(protectedThis.get());
            pane->setIdentifier(static_cast<uint64_t>(*identifier));
            protectedThis->m_sidebarPanes.set(static_cast<uint64_t>(*identifier), pane);
            callback->call(toJS(callback->globalContext(), pane.ptr()));
        }, extensionContext().identifier());
}

void WebExtensionAPIDevToolsExtensionSidebarPaneHaiku::setObject(WebPageProxyIdentifier page, const String& jsonObject, const String& rootTitle, Ref<WebExtensionCallbackHandler>&& callback, String&)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/devtools/panels#method-setObject
    Ref arguments = JSON::Object::create();
    if (!rootTitle.isNull())
        arguments->setString("rootTitle"_s, rootTitle);
    arguments->setDouble("pane"_s, static_cast<double>(m_identifier));
    // The value as JSON; a string is JSON to show (Chrome's jsonObject),
    // shown as it is when it is not JSON.
    RefPtr object = JSON::Value::parseJSON(jsonObject);
    RefPtr shown = object;
    if (object && object->type() == JSON::Value::Type::String) {
        shown = JSON::Value::parseJSON(object->asString());
        if (!shown)
            shown = object;
    }
    arguments->setValue("object"_s, shown ? shown.releaseNonNull() : JSON::Value::null());
    sendDevToolsRequestHaiku(extensionContext(), page, "sidebar.setObject"_s, arguments->toJSONString(), WTF::move(callback));
}

void WebExtensionAPIDevToolsExtensionSidebarPaneHaiku::setExpression(WebPageProxyIdentifier page, const String& expression, const String& rootTitle, Ref<WebExtensionCallbackHandler>&& callback, String&)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/devtools/panels#method-setExpression
    Ref arguments = JSON::Object::create();
    if (!rootTitle.isNull())
        arguments->setString("rootTitle"_s, rootTitle);
    arguments->setDouble("pane"_s, static_cast<double>(m_identifier));
    arguments->setString("expression"_s, expression);
    sendDevToolsRequestHaiku(extensionContext(), page, "sidebar.setExpression"_s, arguments->toJSONString(), WTF::move(callback));
}

void WebExtensionAPIDevToolsExtensionSidebarPaneHaiku::setPage(WebPageProxyIdentifier page, const String& path, String& exception)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/devtools/panels#method-setPage
    if (path.isEmpty()) {
        exception = toErrorString(nullString(), "path"_s, "it cannot be empty"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    arguments->setDouble("pane"_s, static_cast<double>(m_identifier));
    arguments->setString("pagePath"_s, path);
    postDevToolsRequestHaiku(extensionContext(), page, "sidebar.setPage"_s, arguments->toJSONString());
}

void WebExtensionAPIDevToolsExtensionSidebarPaneHaiku::setHeight(WebPageProxyIdentifier page, const String& height, String& exception)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/devtools/panels#method-setHeight
    // A CSS length ("8ex", "200px"): the tools use its number of pixels (ex and em as 8 pixels).
    auto trimmed = height.trim(isASCIIWhitespace<char16_t>);
    size_t end = 0;
    while (end < trimmed.length() && (isASCIIDigit(trimmed[end]) || trimmed[end] == '.'))
        ++end;
    bool valid = end > 0;
    double number = valid ? StringView { trimmed }.left(end).toDouble(valid) : 0;
    auto unit = trimmed.substring(end).convertToASCIILowercase();
    if (!valid || number < 0 || (!unit.isEmpty() && unit != "px"_s && unit != "ex"_s && unit != "em"_s)) {
        exception = toErrorString(nullString(), "height"_s, "a CSS length is expected (as \"8ex\" or \"200px\")"_s);
        return;
    }
    double pixels = unit == "ex"_s || unit == "em"_s ? number * (unit == "em"_s ? 13 : 8) : number;
    Ref arguments = JSON::Object::create();
    arguments->setDouble("pane"_s, static_cast<double>(m_identifier));
    arguments->setDouble("height"_s, pixels);
    postDevToolsRequestHaiku(extensionContext(), page, "sidebar.setHeight"_s, arguments->toJSONString());
}

WebExtensionAPIEvent& WebExtensionAPIDevToolsExtensionSidebarPaneHaiku::onShown()
{
    if (!m_onShown)
        m_onShown = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DevToolsExtensionSidebarPaneOnShown);
    return *m_onShown;
}

WebExtensionAPIEvent& WebExtensionAPIDevToolsExtensionSidebarPaneHaiku::onHidden()
{
    if (!m_onHidden)
        m_onHidden = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DevToolsExtensionSidebarPaneOnHidden);
    return *m_onHidden;
}

// recorder and performance

void WebExtensionAPIDevToolsRecorderHaiku::registerRecorderExtensionPlugin(RefPtr<JSON::Value>, const String&, const String&, Ref<WebExtensionCallbackHandler>&& callback, String&)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/devtools/recorder
    // Accepted: there is no Recorder panel to offer the plugin's export in.
    callback->call();
}

void WebExtensionAPIDevToolsRecorderHaiku::unregisterRecorderExtensionPlugin(RefPtr<JSON::Value>, Ref<WebExtensionCallbackHandler>&& callback, String&)
{
    callback->call();
}

void WebExtensionAPIDevToolsRecorderHaiku::createView(const String&, const String&, Ref<WebExtensionCallbackHandler>&& callback, String&)
{
    callback->reportError("devtools.recorder.createView() is not supported: Summit's developer tools have no Recorder panel"_s);
}

WebExtensionAPIEvent& WebExtensionAPIDevToolsPerformanceHaiku::onProfilingStarted()
{
    if (!m_onProfilingStarted)
        m_onProfilingStarted = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DevToolsInspectedWindowOnResourceAdded);
    return *m_onProfilingStarted;
}

WebExtensionAPIEvent& WebExtensionAPIDevToolsPerformanceHaiku::onProfilingStopped()
{
    if (!m_onProfilingStopped)
        m_onProfilingStopped = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DevToolsInspectedWindowOnResourceAdded);
    return *m_onProfilingStopped;
}

WebExtensionAPIEvent& WebExtensionAPIDevToolsExtensionPanelHaiku::onShown()
{
    if (!m_onShown)
        m_onShown = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DevToolsExtensionPanelOnShown);
    return *m_onShown;
}

WebExtensionAPIEvent& WebExtensionAPIDevToolsExtensionPanelHaiku::onHidden()
{
    if (!m_onHidden)
        m_onHidden = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DevToolsExtensionPanelOnHidden);
    return *m_onHidden;
}

WebExtensionAPIEvent& WebExtensionAPIDevToolsElementsPanelHaiku::onSelectionChanged()
{
    if (!m_onSelectionChanged)
        m_onSelectionChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DevToolsElementsPanelOnSelectionChanged);
    return *m_onSelectionChanged;
}

// devtools.network.onRequestFinished's entries: getContent(callback(content,
// encoding)), or without a callback a promise of [content, mimeType] (as
// Firefox's). The tools window has the body (its Network panel's); the entry
// names its request by _serial.
struct HARGetContentHaiku {
    WebPageProxyIdentifier page;
    WebExtensionContextIdentifier context;
    double serial { 0 };
    String url;
    String mimeType;
};

static JSValueRef harGetContentHaiku(JSContextRef context, JSObjectRef function, JSObjectRef, size_t argumentCount, const JSValueRef arguments[], JSValueRef*)
{
    auto* request = static_cast<HARGetContentHaiku*>(JSObjectGetPrivate(function));
    if (!request)
        return JSValueMakeUndefined(context);
    auto globalContext = JSContextGetGlobalContext(context);
    Protected<JSValueRef> callback;
    Protected<JSValueRef> resolve;
    JSValueRef promise = JSValueMakeUndefined(context);
    if (argumentCount && JSValueIsObject(context, arguments[0]) && JSObjectIsFunction(context, const_cast<JSObjectRef>(arguments[0])))
        callback = Protected<JSValueRef>(globalContext, arguments[0]);
    else {
        JSObjectRef resolveFunction = nullptr;
        JSObjectRef rejectFunction = nullptr;
        promise = JSObjectMakeDeferredPromise(context, &resolveFunction, &rejectFunction, nullptr);
        if (!promise || !resolveFunction)
            return JSValueMakeUndefined(context);
        resolve = Protected<JSValueRef>(globalContext, resolveFunction);
    }
    Ref parameters = JSON::Object::create();
    parameters->setDouble("serial"_s, request->serial);
    parameters->setString("url"_s, request->url);
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::DevToolsHaiku(request->page, "network.getContent"_s, parameters->toJSONString()),
        [callback = WTF::move(callback), resolve = WTF::move(resolve), mimeType = request->mimeType](std::expected<String, WebExtensionError>&& result) {
            RefPtr value = result ? JSON::Value::parseJSON(*result) : nullptr;
            RefPtr answer = value ? value->asObject() : nullptr;
            auto content = answer ? answer->getString("content"_s) : String();
            auto encoding = answer ? answer->getString("encoding"_s) : String();
            if (callback) {
                auto context = callback.context();
                JSValueRef values[] = { content.isNull() ? JSValueMakeNull(context.get()) : toJSValueRef(context.get(), content), toJSValueRef(context.get(), encoding) };
                JSObjectCallAsFunction(context.get(), const_cast<JSObjectRef>(callback.get()), nullptr, 2, values, nullptr);
                return;
            }
            if (resolve) {
                auto context = resolve.context();
                JSValueRef pair[] = { content.isNull() ? JSValueMakeNull(context.get()) : toJSValueRef(context.get(), content), toJSValueRef(context.get(), mimeType) };
                JSValueRef array = JSObjectMakeArray(context.get(), 2, pair, nullptr);
                JSObjectCallAsFunction(context.get(), const_cast<JSObjectRef>(resolve.get()), nullptr, 1, &array, nullptr);
            }
        }, request->context);
    return promise;
}

static void addHARGetContentHaiku(JSContextRef context, JSObjectRef entry, WebPageProxyIdentifier page, WebExtensionContextIdentifier contextIdentifier, JSON::Object& description)
{
    static JSClassRef getContentClass = [] {
        JSClassDefinition definition = kJSClassDefinitionEmpty;
        definition.className = "SummitHARGetContent";
        definition.callAsFunction = harGetContentHaiku;
        definition.finalize = [](JSObjectRef object) {
            delete static_cast<HARGetContentHaiku*>(JSObjectGetPrivate(object));
        };
        return JSClassCreate(&definition);
    }();
    RefPtr request = description.getObject("request"_s);
    RefPtr response = description.getObject("response"_s);
    RefPtr content = response ? response->getObject("content"_s) : nullptr;
    auto* data = new HARGetContentHaiku { page, contextIdentifier, description.getDouble("_serial"_s).value_or(0),
        request ? request->getString("url"_s) : String(), content ? content->getString("mimeType"_s) : String() };
    JSObjectRef function = JSObjectMake(context, getContentClass, data);
    if (JSRetainPtr name = toJSString("getContent"_s))
        JSObjectSetProperty(context, entry, name.get(), function, kJSPropertyAttributeDontEnum, nullptr);
}

// Events of the tools inspecting tab, for that tab's devtools pages and panel
// pages in this process. panel: the panel, sidebar pane or button the event
// is about. frame: the main frame of that panel's or pane's page, whose
// window onShown hands its listeners.
//
// The tools' other events come as DevToolsInspectedWindowOnResourceAdded
// with {event, ...}: "resource-added" and "resource-committed" {resource,
// content}, "open-resource" {resource, lineNumber, columnNumber},
// "profiling-started" and "profiling-stopped". A button's click comes as
// DevToolsExtensionPanelOnSearch for the button ({clicked: true}).
void WebExtensionContextProxy::dispatchDevToolsEventHaiku(WebExtensionEventListenerType type, WebExtensionTabIdentifier tab, uint64_t panel, const String& argumentJSON, std::optional<WebCore::FrameIdentifier> frameIdentifier)
{
    if (type == WebExtensionEventListenerType::DevToolsPanelsOnThemeChanged) {
        RefPtr value = JSON::Value::parseJSON(argumentJSON);
        auto theme = value ? value->asString() : String();
        if (theme.isEmpty())
            return;
        if (m_devToolsThemesHaiku.get(tab.toUInt64()) == theme)
            return;
        m_devToolsThemesHaiku.set(tab.toUInt64(), theme);
    }
    RefPtr argumentValue = JSON::Value::parseJSON(argumentJSON);
    RefPtr argument = argumentValue ? argumentValue->asObject() : nullptr;
    RefPtr panelFrame = frameIdentifier ? WebProcess::singleton().webFrame(*frameIdentifier) : nullptr;
    auto windowArgument = [&](JSContextRef context) {
        return panelFrame ? toWindowObject(context, *panelFrame) : JSValueMakeUndefined(context);
    };
    enumerateFramesAndNamespaceObjects([&](WebFrame& frame, WebExtensionAPINamespace& namespaceObject) {
        RefPtr page = frame.page();
        if (!page || tabIdentifier(*page) != tab || (!isInspectorPage(*page) && !isInspectorBackgroundPage(*page)))
            return;
        RefPtr devtools = namespaceObject.devtoolsHaikuIfCreated();
        if (!devtools)
            return;
        Ref panels = devtools->panels();
        auto sidebarPane = [&]() -> RefPtr<WebExtensionAPIDevToolsExtensionSidebarPaneHaiku> {
            for (auto* owner : { panels->elementsIfCreated(), panels->sourcesIfCreated() }) {
                if (RefPtr pane = owner ? owner->sidebarPane(panel) : nullptr)
                    return pane;
            }
            return nullptr;
        };
        switch (type) {
        case WebExtensionEventListenerType::DevToolsExtensionPanelOnShown:
        case WebExtensionEventListenerType::DevToolsExtensionPanelOnHidden: {
            RefPtr extensionPanel = panels->extensionPanel(panel);
            if (!extensionPanel)
                return;
            if (type == WebExtensionEventListenerType::DevToolsExtensionPanelOnHidden) {
                extensionPanel->onHidden().invokeListeners();
                return;
            }
            // Copy the listeners since call() can trigger a mutation of the listeners.
            auto listeners = extensionPanel->onShown().listeners();
            for (RefPtr listener : listeners)
                listener->call(windowArgument(listener->globalContext()));
            return;
        }
        case WebExtensionEventListenerType::DevToolsExtensionSidebarPaneOnShown:
        case WebExtensionEventListenerType::DevToolsExtensionSidebarPaneOnHidden: {
            RefPtr pane = sidebarPane();
            if (!pane)
                return;
            if (type == WebExtensionEventListenerType::DevToolsExtensionSidebarPaneOnHidden) {
                pane->onHidden().invokeListeners();
                return;
            }
            auto listeners = pane->onShown().listeners();
            for (RefPtr listener : listeners)
                listener->call(windowArgument(listener->globalContext()));
            return;
        }
        case WebExtensionEventListenerType::DevToolsExtensionPanelOnSearch: {
            if (!argument)
                return;
            if (RefPtr extensionPanel = panels->extensionPanel(panel)) {
                // onSearch(action, queryString): performSearch, nextSearchResult,
                // previousSearchResult, cancelSearch.
                auto action = argument->getString("action"_s);
                auto query = argument->getString("queryString"_s);
                extensionPanel->onSearch().invokeListenersWithArgumentFactory<2>([&](JSGlobalContextRef context) {
                    return std::array<Protected<JSValueRef>, 2> { Protected<JSValueRef>(context, toJSValueRef(context, action)),
                        Protected<JSValueRef>(context, query.isNull() ? JSValueMakeUndefined(context) : toJSValueRef(context, query)) };
                });
                return;
            }
            for (auto& entry : panels->extensionPanels()) {
                if (RefPtr button = entry.value->button(panel)) {
                    button->onClicked().invokeListeners();
                    return;
                }
            }
            return;
        }
        case WebExtensionEventListenerType::DevToolsInspectedWindowOnResourceAdded: {
            if (!argument)
                return;
            auto event = argument->getString("event"_s);
            RefPtr description = argument->getObject("resource"_s);
            if (event == "profiling-started"_s) {
                devtools->performance().onProfilingStarted().invokeListeners();
                return;
            }
            if (event == "profiling-stopped"_s) {
                devtools->performance().onProfilingStopped().invokeListeners();
                return;
            }
            if (!description)
                return;
            Ref inspectedWindow = devtools->inspectedWindow();
            if (event == "resource-added"_s) {
                inspectedWindow->onResourceAdded().invokeListenersWithArgumentFactory<1>([&](JSGlobalContextRef context) {
                    return std::array<Protected<JSValueRef>, 1> { Protected<JSValueRef>(context, toJS(context, devToolsResourceHaiku(inspectedWindow.get(), *description).ptr())) };
                });
                return;
            }
            if (event == "resource-committed"_s) {
                auto content = argument->getString("content"_s);
                inspectedWindow->onResourceContentCommitted().invokeListenersWithArgumentFactory<2>([&](JSGlobalContextRef context) {
                    return std::array<Protected<JSValueRef>, 2> { Protected<JSValueRef>(context, toJS(context, devToolsResourceHaiku(inspectedWindow.get(), *description).ptr())),
                        Protected<JSValueRef>(context, toJSValueRef(context, content)) };
                });
                return;
            }
            if (event == "open-resource"_s) {
                RefPtr handler = panels->openResourceHandler();
                if (!handler)
                    return;
                auto context = handler->globalContext();
                Protected<JSValueRef> resource(context, toJS(context, devToolsResourceHaiku(inspectedWindow.get(), *description).ptr()));
                Protected<JSValueRef> line(context, JSValueMakeNumber(context, argument->getDouble("lineNumber"_s).value_or(0)));
                Protected<JSValueRef> column(context, JSValueMakeNumber(context, argument->getDouble("columnNumber"_s).value_or(0)));
                handler->call(resource.get(), line.get(), column.get());
            }
            return;
        }
        case WebExtensionEventListenerType::DevToolsNetworkOnNavigated:
            devtools->network().onNavigated().invokeListenersWithJSONArgument(argumentJSON);
            return;
        case WebExtensionEventListenerType::DevToolsNetworkOnRequestFinished: {
            // The HAR entry, with getContent() for the response's body.
            auto pageProxy = page->webPageProxyIdentifier();
            auto contextIdentifier = identifier();
            devtools->network().onRequestFinished().invokeListenersWithArgumentFactory<1>([&](JSGlobalContextRef context) {
                JSValueRef entry = fromJSON(context, argumentValue);
                if (entry && JSValueIsObject(context, entry) && argument)
                    addHARGetContentHaiku(context, const_cast<JSObjectRef>(entry), pageProxy, contextIdentifier, *argument);
                return std::array<Protected<JSValueRef>, 1> { Protected<JSValueRef>(context, entry ? entry : JSValueMakeNull(context)) };
            });
            return;
        }
        case WebExtensionEventListenerType::DevToolsPanelsOnThemeChanged:
            panels->onThemeChanged().invokeListenersWithJSONArgument(argumentJSON);
            // setThemeChangeHandler's handler, given the theme's name.
            if (RefPtr handler = panels->themeChangeHandler()) {
                auto context = handler->globalContext();
                Protected<JSValueRef> theme(context, fromJSON(context, argumentValue));
                handler->call(theme.get());
            }
            return;
        case WebExtensionEventListenerType::DevToolsElementsPanelOnSelectionChanged:
            panels->elements().onSelectionChanged().invokeListeners();
            return;
        default:
            return;
        }
    });
}

String WebExtensionContextProxy::devToolsThemeHaiku(WebPage& page) const
{
    auto tab = tabIdentifier(page);
    auto theme = tab ? m_devToolsThemesHaiku.get(tab->toUInt64()) : String();
    return theme.isEmpty() ? "light"_s : theme;
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
