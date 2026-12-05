/*
 * Copyright (C) 2023 Apple Inc. All rights reserved.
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

/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPITabs.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "MessageSenderInlines.h"
#include "WebExtensionAPINamespace.h"
#include "WebExtensionAPIPort.h"
#include "WebExtensionAPIRuntime.h"
#include "WebExtensionAPITabGroups.h"
#include "WebExtensionConstants.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionMatchPattern.h"
#include "WebExtensionMessageSenderParameters.h"
#include "WebExtensionMessageTargetParameters.h"
#include "WebExtensionScriptInjectionParameters.h"
#include "WebExtensionTab.h"
#include "WebExtensionTabCommandParser.h"
#include "WebExtensionTabQueryParser.h"
#include "WebExtensionTabScriptParser.h"
#include <WebCore/SerializedScriptValue.h>
#include "WebExtensionUtilities.h"
#include "JSWebExtensionTabParameters.h"
#include "JSWebExtensionWindowParameters.h"
#include "WebExtensionTabQueryParameters.h"
#include "WebExtensionWindowParameters.h"
#include "WebFrame.h"
#include "WebProcess.h"
#include "WebPage.h"
#include <WebCore/UserGestureIndicator.h>
#include <wtf/HashSet.h>

namespace WebKit {
static void callWithTab(WebExtensionCallbackHandler& callback, std::expected<std::optional<WebExtensionTabParameters>, WebExtensionError>&& result)
{
    if (!result) {
        callback.reportError(result.error());
        return;
    }
    auto context = callback.globalContext();
    Protected<JSValueRef> value(context, *result
        ? toWebAPI(context, **result)
        : JSValueMakeUndefined(context));
    callback.call(value.get());
}

void WebExtensionAPITabs::get(double identifier, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    auto tab = toWebExtensionTabIdentifier(identifier);
    if (!isValid(tab)) {
        exception = "tabID must be a valid tab identifier"_s;
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsGet(*tab),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<std::optional<WebExtensionTabParameters>, WebExtensionError>&& result) {
            callWithTab(callback.get(), WTF::move(result));
        }, extensionContext().identifier());
}

void WebExtensionAPITabs::getCurrent(WebPageProxyIdentifier page, Ref<WebExtensionCallbackHandler>&& callback)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsGetCurrent(page),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<std::optional<WebExtensionTabParameters>, WebExtensionError>&& result) {
            callWithTab(callback.get(), WTF::move(result));
        }, extensionContext().identifier());
}

void WebExtensionAPITabs::query(WebPageProxyIdentifier page, RefPtr<JSON::Value> info, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // windows.WINDOW_ID_NONE (-1), as windows.onFocusChanged reports when no
    // browser window has the focus: no tabs, as in Firefox (Multi-Account
    // Containers queries it so).
    if (RefPtr object = info ? info->asObject() : nullptr; object && object->getDouble("windowId"_s) == -1.0) {
        auto context = callback->globalContext();
        Protected<JSObjectRef> none(context, JSObjectMakeArray(context, 0, nullptr, nullptr));
        callback->call(none.get());
        return;
    }
    auto parameters = parseWebExtensionTabQuery(info.get());
    if (!parameters) {
        exception = parameters.error();
        return;
    }
    // The tabs of a tab group, or with -1 (TAB_GROUP_ID_NONE) those of none
    // (WebExtensionTabQueryParser checked it).
    std::optional<int32_t> group;
    if (RefPtr object = info ? info->asObject() : nullptr) {
        if (auto groupId = object->getDouble("groupId"_s))
            group = *groupId > std::numeric_limits<int32_t>::max() ? std::numeric_limits<int32_t>::max() : static_cast<int32_t>(*groupId);
    }
    // Firefox's cookieStoreId filter (WebExtensionTabQueryParser checked it).
    std::optional<HashSet<String>> cookieStores;
    if (RefPtr object = info ? info->asObject() : nullptr) {
        if (RefPtr value = object->getValue("cookieStoreId"_s)) {
            cookieStores = HashSet<String> { };
            if (RefPtr array = value->asArray()) {
                for (auto& entry : *array)
                    cookieStores->add(entry->asString());
            } else
                cookieStores->add(value->asString());
        }
    }
    // Fields every tab carries, filtered here: openerTabId, autoDiscardable,
    // attention, Firefox's camera, microphone and screen, frozen, splitViewId.
    struct ExtraFilters {
        std::optional<double> opener, splitView;
        std::optional<bool> autoDiscardable, attention, camera, microphone, screen, frozen;
    } extra;
    if (RefPtr object = info ? info->asObject() : nullptr) {
        extra.opener = object->getDouble("openerTabId"_s);
        extra.splitView = object->getDouble("splitViewId"_s);
        extra.autoDiscardable = object->getBoolean("autoDiscardable"_s);
        extra.attention = object->getBoolean("attention"_s);
        extra.camera = object->getBoolean("camera"_s);
        extra.microphone = object->getBoolean("microphone"_s);
        extra.frozen = object->getBoolean("frozen"_s);
        if (RefPtr screen = object->getValue("screen"_s))
            extra.screen = screen->asBoolean() ? *screen->asBoolean() : true;
    }
    auto matchesExtra = [extra](const WebExtensionTabParameters& tab) {
        auto sharing = tab.sharingState.value_or(0);
        double opener = tab.parentTabIdentifier ? toWebAPI(*tab.parentTabIdentifier) : -1;
        return (!extra.opener || *extra.opener == opener)
            && (!extra.splitView || *extra.splitView == tab.splitViewIdentifier.value_or(-1))
            && (!extra.autoDiscardable || *extra.autoDiscardable == tab.autoDiscardable.value_or(true))
            && (!extra.attention || *extra.attention == tab.attention.value_or(false))
            && (!extra.frozen || *extra.frozen == tab.frozen.value_or(false))
            && (!extra.camera || *extra.camera == !!(sharing & WebExtensionTabParameters::SharingCamera))
            && (!extra.microphone || *extra.microphone == !!(sharing & WebExtensionTabParameters::SharingMicrophone))
            && (!extra.screen || *extra.screen == !!(sharing & WebExtensionTabParameters::SharingScreen));
    };
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsQuery(page, WTF::move(*parameters)),
        [protectedThis = Ref { *this }, callback = WTF::move(callback), cookieStores = WTF::move(cookieStores), group, matchesExtra](std::expected<Vector<WebExtensionTabParameters>, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            auto context = callback->globalContext();
            Vector<Protected<JSValueRef>> protectedTabs;
            Vector<JSValueRef> tabs;
            for (auto& tab : *result) {
                if (cookieStores && (!tab.cookieStoreIdentifier || !cookieStores->contains(*tab.cookieStoreIdentifier)))
                    continue;
                if (group && tab.groupIdentifier.value_or(-1) != *group)
                    continue;
                if (!matchesExtra(tab))
                    continue;
                protectedTabs.append(Protected<JSValueRef>(context, toWebAPI(context, tab)));
                tabs.append(protectedTabs.last().get());
            }
            Protected<JSObjectRef> array(context, JSObjectMakeArray(context, tabs.size(), tabs.span().data(), nullptr));
            callback->call(array.get());
        }, extensionContext().identifier());
}

void WebExtensionAPITabs::sendMessage(WebFrame& frame, JSContextRef context, double identifier, JSValueRef serializableMessage, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/sendMessage

    auto tab = toWebExtensionTabIdentifier(identifier);
    if (!isValid(tab)) {
        exception = "tabID must be a valid tab identifier"_s;
        return;
    }
    WebExtensionMessageTargetParameters target;
    bool usesStructuredClone = usesStructuredCloneMessageSerialization();
    if (options && !options->isNull()) {
        auto object = options->asObject();
        if (!object) {
            exception = "options must be an object"_s;
            return;
        }
        for (auto& key : object->keys()) {
            if (key != "frameId"_s && key != "documentId"_s && key != "serialization"_s) {
                exception = "options contains an unsupported field"_s;
                return;
            }
        }
        if (auto value = object->getValue("serialization"_s); value && !value->isNull()) {
            if (value->type() != JSON::Value::Type::String) {
                exception = toErrorString(nullString(), "options.serialization"_s, "a string is expected"_s);
                return;
            }
            if (!parseMessageSerializationOption(value->asString(), "options.serialization"_s, usesStructuredClone, exception))
                return;
        }
        if (auto value = object->getValue("frameId"_s); value && !value->isNull()) {
            auto number = value->asDouble();
            auto frameIdentifier = number ? toWebExtensionFrameIdentifier(*number) : std::nullopt;
            if (!isValid(frameIdentifier)) {
                exception = "frameId must be a nonnegative integer frame identifier"_s;
                return;
            }
            target.frameIdentifier = *frameIdentifier;
        }
        if (auto value = object->getValue("documentId"_s); value && !value->isNull()) {
            auto documentIdentifier = WTF::UUID::parse(value->asString());
            if (!documentIdentifier) {
                exception = "documentId must be a document identifier"_s;
                return;
            }
            target.documentIdentifier = *documentIdentifier;
        }
    }

    std::optional<WebExtensionMessage> message;
    // A null message is sent as JSON null, as Chrome sends it; serializeMessage() refuses null.
    if (JSValueIsNull(context, serializableMessage))
        message = WebExtensionMessage { String { "null"_s } };
    else
        message = serializeMessage(context, serializableMessage, usesStructuredClone, exception);
    if (!message)
        return;

    if (message->length() > webExtensionMaxMessageLength) {
        exception = "message exceeded the maximum allowed length"_s;
        return;
    }

    sendMessageHaiku(frame, *tab, WTF::move(*message), target, usesStructuredClone, WTF::move(callback), exception);
}

void WebExtensionAPITabs::sendMessageHaiku(WebFrame& frame, WebExtensionTabIdentifier tab, WebExtensionMessage&& message, const WebExtensionMessageTargetParameters& target, bool usesStructuredClone, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    auto document = toDocumentIdentifier(frame);
    RefPtr page = frame.page();
    if (!document || !page) {
        exception = "the sending document is unavailable"_s;
        return;
    }
    WebExtensionMessageSenderParameters sender {
        extensionContext().uniqueIdentifier(),
        std::nullopt, // tabParameters
        toWebExtensionFrameIdentifier(frame),
        page->webPageProxyIdentifier(),
        contentWorldType(),
        frame.url(),
        *document,
        std::nullopt, // windowIdentifier
        usesStructuredClone,
    };
    bool userGesture = WebCore::UserGestureIndicator::processingUserGesture();
    // The message keeps any Blob it references alive, so hold it until the receiver replies.
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsSendMessage(tab, message, target, sender, userGesture),
        [protectedThis = Ref { *this }, callback = WTF::move(callback), message](std::expected<WebExtensionMessage, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            callback->call(result->toJSValue(callback->globalContext()));
        }, extensionContext().identifier());
}

bool WebExtensionAPITabs::isPropertyAllowed(const ASCIILiteral& name, WebPage*)
{
    // The dynamic tabs functions are the injection calls Manifest V3 replaced
    // with the scripting namespace, and getSelected, which tabs.query replaced.
    Ref context = extensionContext();
    return (name == "executeScript"_s || name == "insertCSS"_s || name == "removeCSS"_s || name == "getSelected"_s
        || name == "getAllInWindow"_s || name == "sendRequest"_s || name == "onActiveChanged"_s || name == "onSelectionChanged"_s || name == "onHighlightChanged"_s)
        && isForMainWorld() && !context->supportsManifestVersion(3) && !context->isUnsupportedAPI(propertyPath(), name);
}

// The browser's tab groups (WebExtensionAPITabGroups). options: tabIds (a
// tab identifier or an array of them), groupId (an existing group) or
// createProperties.windowId (the new group's window). The answer is the group.
void WebExtensionAPITabs::group(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = options ? options->asObject() : nullptr;
    if (!object) {
        exception = toErrorString(nullString(), "options"_s, "an object is expected"_s);
        return;
    }
    RefPtr tabIds = object->getValue("tabIds"_s);
    auto identifiers = parseWebExtensionTabIdentifiers(tabIds.get());
    if (!identifiers) {
        exception = identifiers.error();
        return;
    }
    Ref arguments = JSON::Object::create();
    Ref list = JSON::Array::create();
    for (auto identifier : *identifiers)
        list->pushDouble(toWebAPI(identifier));
    arguments->setArray("tabIds"_s, WTF::move(list));
    if (RefPtr groupId = object->getValue("groupId"_s); groupId && groupId->type() != JSON::Value::Type::Null) {
        if (!groupId->asDouble()) {
            exception = toErrorString(nullString(), "groupId"_s, "a number is expected"_s);
            return;
        }
        arguments->setDouble("groupId"_s, *groupId->asDouble());
    }
    if (RefPtr createProperties = object->getValue("createProperties"_s); createProperties && createProperties->type() != JSON::Value::Type::Null) {
        RefPtr properties = createProperties->asObject();
        if (!properties) {
            exception = toErrorString(nullString(), "createProperties"_s, "an object is expected"_s);
            return;
        }
        if (arguments->getValue("groupId"_s)) {
            exception = toErrorString(nullString(), "createProperties"_s, "it cannot be used with groupId"_s);
            return;
        }
        if (auto windowId = properties->getDouble("windowId"_s))
            arguments->setDouble("windowId"_s, *windowId);
    }
    sendTabGroupsMessageHaiku(extensionContext().identifier(), "groupTabs"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPITabs::ungroup(JSContextRef context, JSValueRef tabIds, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // A tab identifier or an array of them, as tabs.remove takes.
    RefPtr values = fromJSValue(context, tabIds);
    auto identifiers = parseWebExtensionTabIdentifiers(values.get());
    if (!identifiers) {
        exception = identifiers.error();
        return;
    }
    Ref arguments = JSON::Object::create();
    Ref list = JSON::Array::create();
    for (auto identifier : *identifiers)
        list->pushDouble(toWebAPI(identifier));
    arguments->setArray("tabIds"_s, WTF::move(list));
    sendTabGroupsMessageHaiku(extensionContext().identifier(), "ungroupTabs"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPITabs::getSelected(WebPageProxyIdentifier page, double windowID, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/getSelected
    // The active tab of the window (default: the current one), as Cocoa does.
    auto window = toWebExtensionWindowIdentifier(windowID);
    bool omitted = std::isnan(windowID) || !windowID;
    if ((!omitted && !window) || (window && !isValid(window))) {
        exception = "'windowId' value is invalid, because it is not a valid window identifier."_s;
        return;
    }
    WebExtensionTabQueryParameters parameters;
    parameters.windowIdentifier = window.value_or(WebExtensionWindowConstants::CurrentIdentifier);
    parameters.active = true;
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsQuery(page, WTF::move(parameters)),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<Vector<WebExtensionTabParameters>, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            if (result->isEmpty()) {
                callback->call();
                return;
            }
            auto context = callback->globalContext();
            Protected<JSValueRef> tab(context, toWebAPI(context, result->first()));
            callback->call(tab.get());
        }, extensionContext().identifier());
}

// An omitted, undefined or null tab identifier selects the calling context's
// current tab in the UI process. Anything else must name a real tab.
static bool parseOptionalTabIdentifier(double tabID, std::optional<WebExtensionTabIdentifier>& identifier, String& exception)
{
    identifier = std::nullopt;
    if (std::isnan(tabID) || !tabID)
        return true;
    identifier = toWebExtensionTabIdentifier(tabID);
    if (isValid(identifier) && tabID <= 9007199254740991.0)
        return true;
    exception = toErrorString(nullString(), "tabId"_s, isNone(identifier) ? "'tabs.TAB_ID_NONE' is not allowed"_s : "it is not a tab identifier"_s);
    return false;
}

// tabs and find methods beyond the upstream messages, answered with JSON by
// WebExtensionTabsExtraHaiku.cpp; they travel in the SidebarActionHaiku
// message as "tabs.METHOD" and "find.METHOD".
void sendTabsExtraMessageHaiku(WebExtensionContextIdentifier context, const String& method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&& callback)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::SidebarActionHaiku(method, arguments->toJSONString()),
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
        }, context);
}

static void callWithVoid(WebExtensionCallbackHandler& callback, std::expected<void, WebExtensionError>&& result)
{
    if (!result) {
        callback.reportError(result.error());
        return;
    }
    callback.call();
}

void WebExtensionAPITabs::createTab(WebPageProxyIdentifier page, RefPtr<JSON::Value> properties, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/create

    auto parameters = parseWebExtensionTabCreateProperties(properties.get(), extensionContext().baseURL());
    if (!parameters) {
        exception = parameters.error();
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsCreate(page, WTF::move(*parameters)),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<std::optional<WebExtensionTabParameters>, WebExtensionError>&& result) {
            callWithTab(callback.get(), WTF::move(result));
        }, extensionContext().identifier());
}

void WebExtensionAPITabs::update(WebPageProxyIdentifier page, double tabID, RefPtr<JSON::Value> properties, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/update

    std::optional<WebExtensionTabIdentifier> tab;
    if (!parseOptionalTabIdentifier(tabID, tab, exception))
        return;
    auto parameters = parseWebExtensionTabUpdateProperties(properties.get(), extensionContext().baseURL());
    if (!parameters) {
        exception = parameters.error();
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsUpdate(page, tab, WTF::move(*parameters)),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<std::optional<WebExtensionTabParameters>, WebExtensionError>&& result) {
            callWithTab(callback.get(), WTF::move(result));
        }, extensionContext().identifier());
}

void WebExtensionAPITabs::captureVisibleTab(WebPageProxyIdentifier page, double windowID, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/captureVisibleTab

    auto window = toWebExtensionWindowIdentifier(windowID);
    if (window && !isValid(window)) {
        exception = "'windowId' value is invalid, because it is not a valid window identifier."_s;
        return;
    }
    auto format = WebExtensionTabImageFormat::PNG;
    uint8_t quality = 92;
    if (options && options->type() != JSON::Value::Type::Null) {
        RefPtr object = options->asObject();
        if (!object) {
            exception = "'options' value is invalid, because an object is expected."_s;
            return;
        }
        if (auto value = object->getValue("format"_s)) {
            auto name = value->asString();
            if (name == "jpeg"_s)
                format = WebExtensionTabImageFormat::JPEG;
            else if (name != "png"_s) {
                exception = "'format' value is invalid, because it must specify either 'png' or 'jpeg'."_s;
                return;
            }
        }
        if (auto value = object->getValue("quality"_s)) {
            auto number = value->asDouble();
            if (!number || *number < 0 || *number > 100) {
                exception = "'quality' value is invalid, because it must specify a number between 0 and 100."_s;
                return;
            }
            quality = static_cast<uint8_t>(*number);
        }
    }
    // Firefox's rect and scale: the page painted again (WebExtensionTabsExtraHaiku.cpp).
    if (RefPtr object = options ? options->asObject() : nullptr; object && (object->getValue("rect"_s) || object->getValue("scale"_s))) {
        Ref arguments = JSON::Object::create();
        if (window && !isCurrent(window))
            arguments->setDouble("windowId"_s, windowID);
        arguments->setObject("options"_s, object.releaseNonNull());
        sendTabsExtraMessageHaiku(extensionContext().identifier(), "tabs.captureVisibleTab"_s, WTF::move(arguments), WTF::move(callback));
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsCaptureVisibleTab(page, window, format, quality),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<URL, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            auto context = callback->globalContext();
            Protected<JSValueRef> value(context, JSValueMakeString(context, toJSString(result->string()).get()));
            callback->call(value.get());
        }, extensionContext().identifier());
}

void WebExtensionAPITabs::move(JSContextRef context, JSValueRef tabIDs, RefPtr<JSON::Value> properties, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/move

    // One tab identifier (a number) or an array of them, as tabs.remove().
    RefPtr values = fromJSValue(context, tabIDs);
    auto identifiers = parseWebExtensionTabIdentifiers(values.get());
    if (!identifiers) {
        exception = identifiers.error();
        return;
    }
    RefPtr object = properties ? properties->asObject() : nullptr;
    if (!object) {
        exception = "'moveProperties' value is invalid, because an object is expected."_s;
        return;
    }
    auto index = object->getDouble("index"_s);
    if (!index) {
        exception = "'moveProperties' value is invalid, because it is missing required keys: 'index'."_s;
        return;
    }
    std::optional<WebExtensionWindowIdentifier> window;
    if (auto windowID = object->getDouble("windowId"_s)) {
        window = toWebExtensionWindowIdentifier(*windowID);
        if (!isValid(window)) {
            exception = "'windowId' value is invalid, because it is not a valid window identifier."_s;
            return;
        }
    }
    bool single = values && values->type() != JSON::Value::Type::Array;
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsMove(WTF::move(*identifiers), window, *index),
        [protectedThis = Ref { *this }, callback = WTF::move(callback), single](std::expected<Vector<WebExtensionTabParameters>, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            // A single identifier answers with its tab, an array with an array.
            if (single && result->size() == 1) {
                callWithTab(callback.get(), std::optional<WebExtensionTabParameters> { WTF::move(result->first()) });
                return;
            }
            auto context = callback->globalContext();
            Vector<JSValueRef> values;
            for (auto& parameters : *result)
                values.append(toWebAPI(context, parameters));
            Protected<JSValueRef> array(context, JSObjectMakeArray(context, values.size(), values.span().data(), nullptr));
            callback->call(array.get());
        }, extensionContext().identifier());
}

void WebExtensionAPITabs::remove(JSContextRef context, JSValueRef tabIDs, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/remove

    RefPtr values = fromJSValue(context, tabIDs);
    auto identifiers = parseWebExtensionTabIdentifiers(values.get());
    if (!identifiers) {
        exception = identifiers.error();
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsRemove(WTF::move(*identifiers)),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) {
            callWithVoid(callback.get(), WTF::move(result));
        }, extensionContext().identifier());
}

void WebExtensionAPITabs::reload(WebPageProxyIdentifier page, double tabID, RefPtr<JSON::Value> properties, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/reload

    std::optional<WebExtensionTabIdentifier> tab;
    if (!parseOptionalTabIdentifier(tabID, tab, exception))
        return;
    auto bypassCache = parseWebExtensionTabReloadProperties(properties.get());
    if (!bypassCache) {
        exception = bypassCache.error();
        return;
    }
    auto reloadFromOrigin = *bypassCache ? ReloadFromOrigin::Yes : ReloadFromOrigin::No;
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsReload(page, tab, reloadFromOrigin),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) {
            callWithVoid(callback.get(), WTF::move(result));
        }, extensionContext().identifier());
}

void WebExtensionAPITabs::duplicate(double tabID, RefPtr<JSON::Value> properties, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/duplicate

    auto tab = toWebExtensionTabIdentifier(tabID);
    if (!isValid(tab)) {
        exception = toErrorString(nullString(), "tabId"_s, "it is not a tab identifier"_s);
        return;
    }
    WebExtensionTabParameters parameters;
    if (properties && !properties->isNull()) {
        RefPtr object = properties->asObject();
        if (!object) {
            exception = toErrorString(nullString(), "duplicateProperties"_s, "an object is expected"_s);
            return;
        }
        if (RefPtr index = object->getValue("index"_s)) {
            auto value = index->asDouble();
            if (!value || *value < 0 || *value != std::floor(*value)) {
                exception = toErrorString(nullString(), "index"_s, "it must be a non-negative integer"_s);
                return;
            }
            parameters.index = static_cast<uint64_t>(*value);
        }
        if (RefPtr active = object->getValue("active"_s)) {
            auto value = active->asBoolean();
            if (!value) {
                exception = toErrorString(nullString(), "active"_s, "a boolean is expected"_s);
                return;
            }
            parameters.active = *value;
        }
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsDuplicate(*tab, parameters),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<std::optional<WebExtensionTabParameters>, WebExtensionError>&& result) {
            callWithTab(callback.get(), WTF::move(result));
        }, extensionContext().identifier());
}

void WebExtensionAPITabs::discard(double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/tabs#method-discard
    // Without a tab the browser unloads its least recently used background tab.

    std::optional<WebExtensionTabIdentifier> tab;
    if (!parseOptionalTabIdentifier(tabID, tab, exception))
        return;
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsDiscardHaiku(tab),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<std::optional<WebExtensionTabParameters>, WebExtensionError>&& result) {
            callWithTab(callback.get(), WTF::move(result));
        }, extensionContext().identifier());
}

void WebExtensionAPITabs::toggleReaderMode(WebPageProxyIdentifier page, double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/toggleReaderMode

    std::optional<WebExtensionTabIdentifier> tab;
    if (!parseOptionalTabIdentifier(tabID, tab, exception))
        return;
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsToggleReaderMode(page, tab),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) {
            callWithVoid(callback.get(), WTF::move(result));
        }, extensionContext().identifier());
}

void WebExtensionAPITabs::getZoom(WebPageProxyIdentifier page, double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/getZoom

    std::optional<WebExtensionTabIdentifier> tab;
    if (!parseOptionalTabIdentifier(tabID, tab, exception))
        return;
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsGetZoom(page, tab),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<double, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            auto context = callback->globalContext();
            Protected<JSValueRef> value(context, JSValueMakeNumber(context, *result));
            callback->call(value.get());
        }, extensionContext().identifier());
}

void WebExtensionAPITabs::detectLanguage(WebPageProxyIdentifier page, double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/detectLanguage

    std::optional<WebExtensionTabIdentifier> tab;
    if (!parseOptionalTabIdentifier(tabID, tab, exception))
        return;
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsDetectLanguage(page, tab),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            auto context = callback->globalContext();
            Protected<JSValueRef> value(context, JSValueMakeString(context, OpaqueJSString::tryCreate(*result).get()));
            callback->call(value.get());
        }, extensionContext().identifier());
}

// Zoom settings: automatic and per site unless an extension asks for
// manual, disabled or per-tab zoom (WebExtensionTabsExtraHaiku.cpp).
void WebExtensionAPITabs::getZoomSettings(double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/getZoomSettings

    std::optional<WebExtensionTabIdentifier> tab;
    if (!parseOptionalTabIdentifier(tabID, tab, exception))
        return;
    Ref arguments = JSON::Object::create();
    if (tab)
        arguments->setDouble("tabId"_s, tabID);
    sendTabsExtraMessageHaiku(extensionContext().identifier(), "tabs.getZoomSettings"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPITabs::setZoomSettings(double tabID, RefPtr<JSON::Value> zoomSettings, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/setZoomSettings

    std::optional<WebExtensionTabIdentifier> tab;
    if (!parseOptionalTabIdentifier(tabID, tab, exception))
        return;
    RefPtr object = zoomSettings ? zoomSettings->asObject() : nullptr;
    if (!object) {
        exception = toErrorString(nullString(), "zoomSettings"_s, "an object is expected"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    if (tab)
        arguments->setDouble("tabId"_s, tabID);
    arguments->setObject("zoomSettings"_s, object.releaseNonNull());
    sendTabsExtraMessageHaiku(extensionContext().identifier(), "tabs.setZoomSettings"_s, WTF::move(arguments), WTF::move(callback));
}

// A tab identifier or an array of them, as JSON.
static RefPtr<JSON::Value> tabIdentifiersJSON(JSContextRef context, JSValueRef tabIds, String& exception)
{
    // As tabs.remove() and tabs.ungroup() read them.
    RefPtr value = tabIds ? fromJSValue(context, tabIds) : nullptr;
    auto identifiers = parseWebExtensionTabIdentifiers(value.get());
    if (!identifiers) {
        exception = identifiers.error();
        return nullptr;
    }
    Ref list = JSON::Array::create();
    for (auto identifier : *identifiers)
        list->pushDouble(toWebAPI(identifier));
    return list;
}

void WebExtensionAPITabs::hide(JSContextRef context, JSValueRef tabIds, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/hide
    RefPtr value = tabIdentifiersJSON(context, tabIds, exception);
    if (!value)
        return;
    Ref arguments = JSON::Object::create();
    arguments->setValue("tabIds"_s, value.releaseNonNull());
    sendTabsExtraMessageHaiku(extensionContext().identifier(), "tabs.hide"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPITabs::show(JSContextRef context, JSValueRef tabIds, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/show
    RefPtr value = tabIdentifiersJSON(context, tabIds, exception);
    if (!value)
        return;
    Ref arguments = JSON::Object::create();
    arguments->setValue("tabIds"_s, value.releaseNonNull());
    sendTabsExtraMessageHaiku(extensionContext().identifier(), "tabs.show"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPITabs::moveInSuccession(JSContextRef context, JSValueRef tabIds, JSValueRef tabId, JSValueRef options, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/moveInSuccession
    RefPtr value = tabIdentifiersJSON(context, tabIds, exception);
    if (!value)
        return;
    // The bindings give the last of two arguments to options:
    // moveInSuccession(tabIds, tabId) has it as a number.
    if ((!tabId || JSValueIsUndefined(context, tabId)) && options && JSValueIsNumber(context, options))
        std::swap(tabId, options);
    Ref arguments = JSON::Object::create();
    arguments->setValue("tabIds"_s, value.releaseNonNull());
    if (tabId && !JSValueIsUndefined(context, tabId) && !JSValueIsNull(context, tabId)) {
        if (!JSValueIsNumber(context, tabId)) {
            exception = toErrorString(nullString(), "tabId"_s, "a tab identifier is expected"_s);
            return;
        }
        arguments->setDouble("tabId"_s, JSValueToNumber(context, tabId, nullptr));
    }
    if (options && JSValueIsObject(context, options) && !JSObjectIsFunction(context, JSValueToObject(context, options, nullptr))) {
        if (RefPtr object = fromJSValue(context, options); object && object->asObject())
            arguments->setObject("options"_s, object->asObject().releaseNonNull());
    }
    sendTabsExtraMessageHaiku(extensionContext().identifier(), "tabs.moveInSuccession"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPITabs::warmup(double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/warmup
    std::optional<WebExtensionTabIdentifier> tab;
    if (!parseOptionalTabIdentifier(tabID, tab, exception))
        return;
    Ref arguments = JSON::Object::create();
    sendTabsExtraMessageHaiku(extensionContext().identifier(), "tabs.warmup"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPITabs::captureTab(double tabID, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/captureTab
    std::optional<WebExtensionTabIdentifier> tab;
    if (!parseOptionalTabIdentifier(tabID, tab, exception))
        return;
    Ref arguments = JSON::Object::create();
    if (tab)
        arguments->setDouble("tabId"_s, tabID);
    if (RefPtr object = options ? options->asObject() : nullptr)
        arguments->setObject("options"_s, object.releaseNonNull());
    sendTabsExtraMessageHaiku(extensionContext().identifier(), "tabs.captureTab"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPITabs::print(Ref<WebExtensionCallbackHandler>&& callback, String&)
{
    sendTabsExtraMessageHaiku(extensionContext().identifier(), "tabs.print"_s, JSON::Object::create(), WTF::move(callback));
}

void WebExtensionAPITabs::printPreview(Ref<WebExtensionCallbackHandler>&& callback, String&)
{
    sendTabsExtraMessageHaiku(extensionContext().identifier(), "tabs.printPreview"_s, JSON::Object::create(), WTF::move(callback));
}

void WebExtensionAPITabs::saveAsPDF(RefPtr<JSON::Value> pageSettings, Ref<WebExtensionCallbackHandler>&& callback, String&)
{
    Ref arguments = JSON::Object::create();
    if (RefPtr object = pageSettings ? pageSettings->asObject() : nullptr)
        arguments->setObject("pageSettings"_s, object.releaseNonNull());
    sendTabsExtraMessageHaiku(extensionContext().identifier(), "tabs.saveAsPDF"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPITabs::createSplit(JSContextRef context, JSValueRef tabIds, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr value = tabIdentifiersJSON(context, tabIds, exception);
    if (!value)
        return;
    if (!value->asArray() || value->asArray()->length() != 2) {
        exception = toErrorString(nullString(), "tabIds"_s, "exactly two tab identifiers are expected"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    arguments->setValue("tabIds"_s, value.releaseNonNull());
    sendTabsExtraMessageHaiku(extensionContext().identifier(), "tabs.createSplit"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPITabs::unsplit(double splitViewId, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    if (!std::isfinite(splitViewId) || std::trunc(splitViewId) != splitViewId || splitViewId < 0) {
        exception = toErrorString(nullString(), "splitViewId"_s, "it is not a split view identifier"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    arguments->setInteger("splitViewId"_s, static_cast<int>(std::min(splitViewId, 2147483647.0)));
    sendTabsExtraMessageHaiku(extensionContext().identifier(), "tabs.unsplit"_s, WTF::move(arguments), WTF::move(callback));
}

// Chrome's tabs.highlight(): Summit's tab strip selects one tab at a time,
// so the first of the tabs (indexes in the window) becomes the active one.
// The answer is the window.
void WebExtensionAPITabs::highlight(WebPageProxyIdentifier page, RefPtr<JSON::Value> highlightInfo, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr info = highlightInfo ? highlightInfo->asObject() : nullptr;
    if (!info) {
        exception = toErrorString(nullString(), "highlightInfo"_s, "an object is expected"_s);
        return;
    }
    std::optional<double> first;
    if (RefPtr tabs = info->getValue("tabs"_s)) {
        if (auto number = tabs->asDouble())
            first = *number;
        else if (RefPtr array = tabs->asArray(); array && array->length())
            first = array->get(0)->asDouble();
    }
    if (!first || *first < 0 || std::trunc(*first) != *first) {
        exception = toErrorString(nullString(), "tabs"_s, "a tab index or an array of them is expected"_s);
        return;
    }
    std::optional<WebExtensionWindowIdentifier> window = WebExtensionWindowConstants::CurrentIdentifier;
    if (auto windowId = info->getDouble("windowId"_s)) {
        window = toWebExtensionWindowIdentifier(*windowId);
        if (!isValid(window)) {
            exception = toErrorString(nullString(), "windowId"_s, "it is not a window identifier"_s);
            return;
        }
    }
    WebExtensionTabQueryParameters query;
    query.windowIdentifier = *window;
    query.index = static_cast<uint64_t>(*first);
    auto contextIdentifier = extensionContext().identifier();
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsQuery(page, WTF::move(query)),
        [page, index = *first, contextIdentifier, callback = WTF::move(callback)](std::expected<Vector<WebExtensionTabParameters>, WebExtensionError>&& result) mutable {
            if (!result || result->isEmpty() || !result->first().identifier) {
                callback->reportError(result ? makeString("tabs.highlight(): No tab at index: "_s, index, "."_s) : result.error());
                return;
            }
            auto tab = result->first();
            WebExtensionTabParameters update;
            update.active = true;
            WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsUpdate(page, tab.identifier, WTF::move(update)),
                [page, window = tab.windowIdentifier, contextIdentifier, callback = WTF::move(callback)](std::expected<std::optional<WebExtensionTabParameters>, WebExtensionError>&& updated) mutable {
                    if (!updated) {
                        callback->reportError(updated.error());
                        return;
                    }
                    if (!window) {
                        callback->call();
                        return;
                    }
                    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::WindowsGet(page, *window, allWebExtensionWindowTypeFilters(), WebExtensionWindow::PopulateTabs::Yes),
                        [callback = WTF::move(callback)](std::expected<WebExtensionWindowParameters, WebExtensionError>&& parameters) {
                            if (!parameters) {
                                callback->reportError(parameters.error());
                                return;
                            }
                            auto context = callback->globalContext();
                            Protected<JSValueRef> value(context, toWebAPI(context, *parameters));
                            callback->call(value.get());
                        }, contextIdentifier);
                }, contextIdentifier);
        }, contextIdentifier);
}

// Chrome's tabs.getAllInWindow(windowId): tabs.query({windowId}).
void WebExtensionAPITabs::getAllInWindow(WebPageProxyIdentifier page, double windowID, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    Ref info = JSON::Object::create();
    if (std::isfinite(windowID) && windowID != -2)
        info->setDouble("windowId"_s, windowID);
    else
        info->setBoolean("currentWindow"_s, true);
    query(page, RefPtr<JSON::Value> { WTF::move(info) }, WTF::move(callback), exception);
}

// Chrome's tabs.sendRequest(): a message to the tab's content scripts, as
// tabs.sendMessage() sends it.
void WebExtensionAPITabs::sendRequest(WebFrame& frame, double tabID, const String& request, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    auto tab = toWebExtensionTabIdentifier(tabID);
    if (!isValid(tab)) {
        exception = "tabID must be a valid tab identifier"_s;
        return;
    }
    if (request.length() > webExtensionMaxMessageLength) {
        exception = "message exceeded the maximum allowed length"_s;
        return;
    }
    sendMessageHaiku(frame, *tab, WebExtensionMessage { String { request } }, { }, false, WTF::move(callback), exception);
}

WebExtensionAPIEvent& WebExtensionAPITabs::onActiveChanged()
{
    if (!m_onActiveChanged)
        m_onActiveChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TabsOnActivated);
    return *m_onActiveChanged;
}

WebExtensionAPIEvent& WebExtensionAPITabs::onSelectionChanged()
{
    if (!m_onSelectionChanged)
        m_onSelectionChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TabsOnActivated);
    return *m_onSelectionChanged;
}

WebExtensionAPIEvent& WebExtensionAPITabs::onHighlightChanged()
{
    if (!m_onHighlightChanged)
        m_onHighlightChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TabsOnHighlighted);
    return *m_onHighlightChanged;
}

void WebExtensionAPITabs::setZoom(WebPageProxyIdentifier page, double tabID, double zoomFactor, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/setZoom

    std::optional<WebExtensionTabIdentifier> tab;
    if (!parseOptionalTabIdentifier(tabID, tab, exception))
        return;
    // 0 restores the default; otherwise Chrome's range.
    if (!std::isfinite(zoomFactor) || (zoomFactor && (zoomFactor < 0.25 || zoomFactor > 5))) {
        exception = toErrorString(nullString(), "zoomFactor"_s, "it must be 0, or between 0.25 and 5"_s);
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsSetZoom(page, tab, zoomFactor),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) {
            callWithVoid(callback.get(), WTF::move(result));
        }, extensionContext().identifier());
}

void WebExtensionAPITabs::goBack(WebPageProxyIdentifier page, double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/goBack

    std::optional<WebExtensionTabIdentifier> tab;
    if (!parseOptionalTabIdentifier(tabID, tab, exception))
        return;
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsGoBack(page, tab),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) {
            callWithVoid(callback.get(), WTF::move(result));
        }, extensionContext().identifier());
}

void WebExtensionAPITabs::goForward(WebPageProxyIdentifier page, double tabID, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/goForward

    std::optional<WebExtensionTabIdentifier> tab;
    if (!parseOptionalTabIdentifier(tabID, tab, exception))
        return;
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsGoForward(page, tab),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) {
            callWithVoid(callback.get(), WTF::move(result));
        }, extensionContext().identifier());
}

void WebExtensionAPITabs::insertCSS(WebPageProxyIdentifier page, double tabID, RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/insertCSS

    if (!isForMainWorld() || extensionContext().supportsManifestVersion(3)) {
        exception = "tabs.insertCSS is available only to Manifest V2 extension pages"_s;
        return;
    }
    std::optional<WebExtensionTabIdentifier> tab;
    if (!parseOptionalTabIdentifier(tabID, tab, exception))
        return;
    auto parameters = parseWebExtensionTabCSSDetails(details.get());
    if (!parameters) {
        exception = parameters.error();
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsInsertCSS(page, tab, WTF::move(*parameters)),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) {
            callWithVoid(callback.get(), WTF::move(result));
        }, extensionContext().identifier());
}

void WebExtensionAPITabs::removeCSS(WebPageProxyIdentifier page, double tabID, RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/removeCSS

    if (!isForMainWorld() || extensionContext().supportsManifestVersion(3)) {
        exception = "tabs.removeCSS is available only to Manifest V2 extension pages"_s;
        return;
    }
    std::optional<WebExtensionTabIdentifier> tab;
    if (!parseOptionalTabIdentifier(tabID, tab, exception))
        return;
    auto parameters = parseWebExtensionTabCSSDetails(details.get());
    if (!parameters) {
        exception = parameters.error();
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsRemoveCSS(page, tab, WTF::move(*parameters)),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<void, WebExtensionError>&& result) {
            callWithVoid(callback.get(), WTF::move(result));
        }, extensionContext().identifier());
}

RefPtr<WebExtensionAPIPort> WebExtensionAPITabs::connect(WebFrame& frame, JSContextRef context, double tabID, RefPtr<JSON::Value> options, String& exception)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/tabs/connect

    auto tab = toWebExtensionTabIdentifier(tabID);
    if (!isValid(tab) || tabID > 9007199254740991.0) {
        exception = toErrorString(nullString(), "tabId"_s, isNone(tab) ? "'tabs.TAB_ID_NONE' is not allowed"_s : "it is not a tab identifier"_s);
        return nullptr;
    }
    auto document = toDocumentIdentifier(frame);
    RefPtr page = frame.page();
    if (!document || !page) {
        exception = toErrorString(nullString(), nullString(), "an unexpected error occured"_s);
        return nullptr;
    }

    String name;
    WebExtensionMessageTargetParameters target;
    bool usesStructuredClone = usesStructuredCloneMessageSerialization();
    if (options && !options->isNull()) {
        RefPtr object = options->asObject();
        if (!object) {
            exception = toErrorString(nullString(), "options"_s, "an object is expected"_s);
            return nullptr;
        }
        if (RefPtr value = object->getValue("serialization"_s); value && !value->isNull()) {
            if (value->type() != JSON::Value::Type::String) {
                exception = toErrorString(nullString(), "options.serialization"_s, "a string is expected"_s);
                return nullptr;
            }
            if (!parseMessageSerializationOption(value->asString(), "options.serialization"_s, usesStructuredClone, exception))
                return nullptr;
        }
        if (RefPtr value = object->getValue("name"_s); value && !value->isNull()) {
            if (value->type() != JSON::Value::Type::String) {
                exception = toErrorString(nullString(), "name"_s, "a string is expected"_s);
                return nullptr;
            }
            name = value->asString();
        }
        if (RefPtr value = object->getValue("frameId"_s); value && !value->isNull()) {
            auto number = value->asDouble();
            auto frameIdentifier = number ? toWebExtensionFrameIdentifier(*number) : std::nullopt;
            if (!isValid(frameIdentifier)) {
                exception = toErrorString(nullString(), "frameId"_s, "it is not a frame identifier"_s);
                return nullptr;
            }
            target.frameIdentifier = *frameIdentifier;
        }
        if (RefPtr value = object->getValue("documentId"_s); value && !value->isNull()) {
            auto documentIdentifier = WTF::UUID::parse(value->asString());
            if (!documentIdentifier) {
                exception = toErrorString(nullString(), "documentId"_s, "it is not a valid document identifier"_s);
                return nullptr;
            }
            target.documentIdentifier = *documentIdentifier;
        }
    }

    WebExtensionMessageSenderParameters sender {
        extensionContext().uniqueIdentifier(),
        std::nullopt, // tabParameters
        toWebExtensionFrameIdentifier(frame),
        page->webPageProxyIdentifier(),
        contentWorldType(),
        frame.url(),
        *document,
        std::nullopt, // windowIdentifier
        usesStructuredClone,
    };

    Ref port = WebExtensionAPIPort::create(*this, page->webPageProxyIdentifier(), WebExtensionContentWorldType::ContentScript, name);
    port->setUsesStructuredCloneMessageSerialization(usesStructuredClone);

    bool userGesture = WebCore::UserGestureIndicator::processingUserGesture();
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsConnect(*tab, port->channelIdentifier(), name, target, sender, userGesture),
        [this, protectedThis = Ref { *this }, port, globalContext = JSRetainPtr { JSContextGetGlobalContext(context) }](std::expected<void, WebExtensionError>&& result) {
            if (result)
                return;

            port->setError(globalContext.get(), protect(runtime())->reportError(result.error(), globalContext.get()));
            port->fireDisconnectEventIfNeeded();
        }, extensionContext().identifier());

    return port;
}

void WebExtensionAPITabs::executeScript(WebPageProxyIdentifier page, double tabID, RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    if (!isForMainWorld() || extensionContext().supportsManifestVersion(3)) {
        exception = "tabs.executeScript is available only to Manifest V2 extension pages"_s;
        return;
    }
    std::optional<WebExtensionTabIdentifier> tab;
    if (!std::isnan(tabID)) {
        tab = toWebExtensionTabIdentifier(tabID);
        if (!isValid(tab) || tabID > 9007199254740991.0) {
            exception = "tabID must be a valid tab identifier"_s;
            return;
        }
    }
    auto parameters = parseWebExtensionTabScript(details.get());
    if (!parameters) {
        exception = parameters.error();
        return;
    }
    bool userGesture = WebCore::UserGestureIndicator::processingUserGesture();
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::TabsExecuteScriptNative(page, tab, *parameters, userGesture),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<Vector<RefPtr<WebCore::SerializedScriptValue>>, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            auto context = callback->globalContext();
            Vector<Protected<JSValueRef>> values;
            Vector<JSValueRef> arguments;
            for (auto& serialized : *result) {
                JSValueRef exception = nullptr;
                auto value = serialized ? serialized->deserialize(context, &exception) : nullptr;
                if (!value || exception) {
                    callback->reportError("the script result could not be cloned into this extension"_s);
                    return;
                }
                values.append(Protected<JSValueRef>(context, value));
                arguments.append(values.last().get());
            }
            JSValueRef exception = nullptr;
            Protected<JSObjectRef> array(context, JSObjectMakeArray(context, arguments.size(), arguments.span().data(), &exception));
            if (!array.get() || exception) {
                callback->reportError("the script result array could not be created"_s);
                return;
            }
            callback->call(array.get());
        }, extensionContext().identifier());
}

WebExtensionAPIEvent& WebExtensionAPITabs::onActivated()
{
    if (!m_onActivated)
        m_onActivated = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TabsOnActivated);
    return *m_onActivated;
}

WebExtensionAPIEvent& WebExtensionAPITabs::onAttached()
{
    if (!m_onAttached)
        m_onAttached = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TabsOnAttached);
    return *m_onAttached;
}

WebExtensionAPIEvent& WebExtensionAPITabs::onCreated()
{
    if (!m_onCreated)
        m_onCreated = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TabsOnCreated);
    return *m_onCreated;
}

WebExtensionAPIEvent& WebExtensionAPITabs::onDetached()
{
    if (!m_onDetached)
        m_onDetached = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TabsOnDetached);
    return *m_onDetached;
}

WebExtensionAPIEvent& WebExtensionAPITabs::onHighlighted()
{
    if (!m_onHighlighted)
        m_onHighlighted = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TabsOnHighlighted);
    return *m_onHighlighted;
}

WebExtensionAPIEvent& WebExtensionAPITabs::onMoved()
{
    if (!m_onMoved)
        m_onMoved = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TabsOnMoved);
    return *m_onMoved;
}

WebExtensionAPIEvent& WebExtensionAPITabs::onRemoved()
{
    if (!m_onRemoved)
        m_onRemoved = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TabsOnRemoved);
    return *m_onRemoved;
}

WebExtensionAPIEvent& WebExtensionAPITabs::onReplaced()
{
    if (!m_onReplaced)
        m_onReplaced = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TabsOnReplaced);
    return *m_onReplaced;
}

WebExtensionAPIEvent& WebExtensionAPITabs::onUpdated()
{
    if (!m_onUpdated)
        m_onUpdated = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TabsOnUpdated);
    return *m_onUpdated;
}

WebExtensionAPIEvent& WebExtensionAPITabs::onZoomChange()
{
    if (!m_onZoomChange)
        m_onZoomChange = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TabsOnZoomChange);
    return *m_onZoomChange;
}

void WebExtensionContextProxy::dispatchTabsZoomChangeEventHaiku(WebExtensionTabIdentifier tab, double oldZoomFactor, double newZoomFactor)
{
    // Summit's zoom is remembered per site, as Chrome's default automatic,
    // per-origin mode.
    auto details = JSON::Object::create();
    details->setDouble("tabId"_s, toWebAPI(tab));
    details->setDouble("oldZoomFactor"_s, oldZoomFactor);
    details->setDouble("newZoomFactor"_s, newZoomFactor);
    auto settings = JSON::Object::create();
    settings->setString("mode"_s, "automatic"_s);
    settings->setString("scope"_s, "per-origin"_s);
    settings->setDouble("defaultZoomFactor"_s, 1);
    details->setObject("zoomSettings"_s, WTF::move(settings));
    auto json = details->toJSONString();
    enumerateNamespaceObjects([&](auto& object) { object.tabs().onZoomChange().invokeListenersWithJSONArguments({ json }); });
}

void WebExtensionContextProxy::dispatchTabsCreatedEvent(const WebExtensionTabParameters& tab)
{
    enumerateNamespaceObjects([&](auto& object) {
        object.tabs().onCreated().template invokeListenersWithArgumentFactory<1>([&](JSGlobalContextRef context) {
            return std::array { Protected<JSValueRef>(context, toWebAPI(context, tab)) };
        });
    });
}

// Firefox's tabs.onUpdated filter ({urls, properties, tabId, windowId}):
// whether the update reaches a listener added with it.
static bool tabsUpdatedFilterMatches(const JSON::Object* filter, const WebExtensionTabParameters& tab, const WebExtensionTabParameters& changed)
{
    if (!filter)
        return true;
    if (auto tabId = filter->getDouble("tabId"_s); tabId && (!tab.identifier || *tabId != toWebAPI(*tab.identifier)))
        return false;
    if (auto windowId = filter->getDouble("windowId"_s); windowId && (!tab.windowIdentifier || *windowId != toWebAPI(*tab.windowIdentifier)))
        return false;
    if (RefPtr urls = filter->getArray("urls"_s)) {
        // A tab whose address the extension may not see matches no pattern.
        if (!tab.url)
            return false;
        bool matched = false;
        for (auto& value : *urls) {
            auto text = value->asString();
            RefPtr pattern = text.isNull() ? nullptr : WebExtensionMatchPattern::getOrCreate(text);
            if (pattern && pattern->matchesURL(*tab.url)) {
                matched = true;
                break;
            }
        }
        if (!matched)
            return false;
    }
    if (RefPtr properties = filter->getArray("properties"_s)) {
        auto has = [&](const String& name) {
            if (name == "attention"_s) return !!changed.attention;
            if (name == "audible"_s) return !!changed.audible;
            if (name == "autoDiscardable"_s) return !!changed.autoDiscardable;
            if (name == "discarded"_s) return !!changed.discarded;
            if (name == "favIconUrl"_s) return !!changed.favIconURL;
            if (name == "hidden"_s) return !!changed.hidden;
            if (name == "isArticle"_s) return !!changed.readerModeAvailable;
            if (name == "mutedInfo"_s) return !!changed.muted;
            if (name == "pinned"_s) return !!changed.pinned;
            if (name == "sharingState"_s) return !!changed.sharingState;
            if (name == "status"_s) return !!changed.loading || !!changed.discarded;
            if (name == "title"_s) return !!changed.title;
            if (name == "url"_s) return !!changed.url;
            return false;
        };
        bool matched = false;
        for (auto& value : *properties) {
            if (has(value->asString())) {
                matched = true;
                break;
            }
        }
        if (!matched)
            return false;
    }
    return true;
}

void WebExtensionContextProxy::dispatchTabsUpdatedEvent(const WebExtensionTabParameters& tab, const WebExtensionTabParameters& changed)
{
    if (!tab.identifier)
        return;
    enumerateNamespaceObjects([&](auto& object) {
        auto& event = object.tabs().onUpdated();
        event.template invokeListenersWithArgumentFactoryIf<3>([&](auto& listener) {
            RefPtr filter = event.filterForListener(listener);
            return tabsUpdatedFilterMatches(filter.get(), tab, changed);
        }, [&](JSGlobalContextRef context) {
            return std::array {
                Protected<JSValueRef>(context, JSValueMakeNumber(context, toWebAPI(*tab.identifier))),
                Protected<JSValueRef>(context, toWebAPI(context, changed)),
                Protected<JSValueRef>(context, toWebAPI(context, tab))
            };
        });
    });
}

void WebExtensionContextProxy::dispatchTabsReplacedEvent(WebExtensionTabIdentifier replaced, WebExtensionTabIdentifier replacement)
{
    auto oldID = String::number(toWebAPI(replaced));
    auto newID = String::number(toWebAPI(replacement));
    enumerateNamespaceObjects([&](auto& object) { object.tabs().onReplaced().invokeListenersWithJSONArguments({ newID, oldID }); });
    // webNavigation.onTabReplaced({replacedTabId, tabId, timeStamp}).
    auto details = JSON::Object::create();
    details->setDouble("replacedTabId"_s, toWebAPI(replaced));
    details->setDouble("tabId"_s, toWebAPI(replacement));
    details->setDouble("timeStamp"_s, WallTime::now().secondsSinceEpoch().milliseconds());
    auto json = details->toJSONString();
    enumerateNamespaceObjects([&](auto& object) { object.webNavigation().onTabReplaced().invokeListenersWithJSONArgument(json, URL { }); });
}

void WebExtensionContextProxy::dispatchTabsDetachedEvent(WebExtensionTabIdentifier tab, WebExtensionWindowIdentifier window, uint64_t position)
{
    for (auto entry : m_tabPageMap) {
        if (entry.value.first == tab) {
            entry.value.second = std::nullopt;
            break;
        }
    }
    auto info = JSON::Object::create();
    info->setDouble("oldWindowId"_s, toWebAPI(window));
    info->setDouble("oldPosition"_s, position);
    auto identifier = String::number(toWebAPI(tab));
    auto json = info->toJSONString();
    enumerateNamespaceObjects([&](auto& object) { object.tabs().onDetached().invokeListenersWithJSONArguments({ identifier, json }); });
}

void WebExtensionContextProxy::dispatchTabsAttachedEvent(WebExtensionTabIdentifier tab, WebExtensionWindowIdentifier window, uint64_t position)
{
    for (auto entry : m_tabPageMap) {
        if (entry.value.first == tab) {
            entry.value.second = window;
            break;
        }
    }
    auto info = JSON::Object::create();
    info->setDouble("newWindowId"_s, toWebAPI(window));
    info->setDouble("newPosition"_s, position);
    auto identifier = String::number(toWebAPI(tab));
    auto json = info->toJSONString();
    enumerateNamespaceObjects([&](auto& object) { object.tabs().onAttached().invokeListenersWithJSONArguments({ identifier, json }); });
}

void WebExtensionContextProxy::dispatchTabsMovedEvent(WebExtensionTabIdentifier tab, WebExtensionWindowIdentifier window, uint64_t from, uint64_t to)
{
    auto info = JSON::Object::create();
    info->setDouble("windowId"_s, toWebAPI(window));
    info->setDouble("fromIndex"_s, from);
    info->setDouble("toIndex"_s, to);
    auto identifier = String::number(toWebAPI(tab));
    auto json = info->toJSONString();
    enumerateNamespaceObjects([&](auto& object) { object.tabs().onMoved().invokeListenersWithJSONArguments({ identifier, json }); });
}

void WebExtensionContextProxy::dispatchTabsActivatedEvent(WebExtensionTabIdentifier previous, WebExtensionTabIdentifier tab, WebExtensionWindowIdentifier window)
{
    auto info = JSON::Object::create();
    if (!isNone(previous))
        info->setDouble("previousTabId"_s, toWebAPI(previous));
    info->setDouble("tabId"_s, toWebAPI(tab));
    info->setDouble("windowId"_s, toWebAPI(window));
    auto json = info->toJSONString();
    // Chrome's Manifest V2 onActiveChanged and onSelectionChanged: (tabId, {windowId}).
    auto selectInfo = JSON::Object::create();
    selectInfo->setDouble("windowId"_s, toWebAPI(window));
    auto selectJSON = selectInfo->toJSONString();
    auto identifier = String::number(toWebAPI(tab));
    enumerateNamespaceObjects([&](auto& object) {
        auto& tabs = object.tabs();
        tabs.onActivated().invokeListenersWithJSONArguments({ json });
        tabs.onActiveChanged().invokeListenersWithJSONArguments({ identifier, selectJSON });
        tabs.onSelectionChanged().invokeListenersWithJSONArguments({ identifier, selectJSON });
    });
}

void WebExtensionContextProxy::dispatchTabsHighlightedEvent(const Vector<WebExtensionTabIdentifier>& tabs, WebExtensionWindowIdentifier window)
{
    auto info = JSON::Object::create();
    auto identifiers = JSON::Array::create();
    for (auto tab : tabs)
        identifiers->pushDouble(toWebAPI(tab));
    info->setDouble("windowId"_s, toWebAPI(window));
    info->setArray("tabIds"_s, WTF::move(identifiers));
    auto json = info->toJSONString();
    enumerateNamespaceObjects([&](auto& object) {
        object.tabs().onHighlighted().invokeListenersWithJSONArguments({ json });
        object.tabs().onHighlightChanged().invokeListenersWithJSONArguments({ json });
    });
}

void WebExtensionContextProxy::dispatchTabsRemovedEvent(WebExtensionTabIdentifier tab, WebExtensionWindowIdentifier window, WebExtensionContextWindowIsClosing closing)
{
    auto info = JSON::Object::create();
    info->setDouble("windowId"_s, toWebAPI(window));
    info->setBoolean("isWindowClosing"_s, closing == WebExtensionContextWindowIsClosing::Yes);
    auto identifier = String::number(toWebAPI(tab));
    auto json = info->toJSONString();
    enumerateNamespaceObjects([&](auto& object) { object.tabs().onRemoved().invokeListenersWithJSONArguments({ identifier, json }); });
}
}
#endif
