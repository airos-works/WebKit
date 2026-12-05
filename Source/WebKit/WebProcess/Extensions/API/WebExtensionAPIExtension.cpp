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
#include "WebExtensionAPIExtension.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "MessageSenderInlines.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#if USE(SUMMIT_EXTENSIONS)
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIRuntime.h"
#include "WebExtensionConstants.h"
#include "WebExtensionFrameIdentifier.h"
#include "WebExtensionMessageSenderParameters.h"
#include "WebExtensionPackageFamily.h"
#include <WebCore/Page.h>
#include <WebCore/UserGestureIndicator.h>
#include <cmath>
#endif
#include "WebFrame.h"
#include "WebPage.h"
#include "WebProcess.h"
#include <wtf/JSONValues.h>
#include <wtf/Vector.h>

namespace WebKit {

bool WebExtensionAPIExtension::isPropertyAllowed(const ASCIILiteral& name, WebPage*)
{
    Ref context = extensionContext();
    if (context->isUnsupportedAPI(propertyPath(), name))
        return false;
#if USE(SUMMIT_EXTENSIONS)
    // Chrome's deprecated members: Manifest V2 only, and not in Firefox.
    if (name == "lastError"_s || name == "getExtensionTabs"_s || name == "sendRequest"_s || name == "onRequest"_s || name == "onRequestExternal"_s)
        return !context->supportsManifestVersion(3) && webExtensionPackageFamily(context->uniqueIdentifier(), context->manifest().get()) != WebExtensionPackageFamily::Firefox;
#endif
    return name == "getURL"_s && !context->supportsManifestVersion(3);
}

URL WebExtensionAPIExtension::getURL(const String& resourcePath, String&)
{
    return URL { extensionContext().baseURL(), resourcePath };
}

JSValueRef WebExtensionAPIExtension::getBackgroundPageForJavaScript(JSContextRef context)
{
    if (!isForMainWorld())
        return JSValueMakeUndefined(context);
    RefPtr page = extensionContext().backgroundPage();
    return page ? toWindowObject(context, *page) : JSValueMakeNull(context);
}

JSValueRef WebExtensionAPIExtension::getViews(JSContextRef context, RefPtr<JSON::Value> filter, String& exception)
{
    if (!isForMainWorld())
        return JSValueMakeUndefined(context);
    std::optional<ViewType> type;
    std::optional<WebExtensionTabIdentifier> tabIdentifier;
    std::optional<WebExtensionWindowIdentifier> windowIdentifier;
    if (filter && !filter->isNull()) {
        RefPtr object = filter->asObject();
        if (!object) {
            exception = "filter must be an object"_s;
            return JSValueMakeUndefined(context);
        }
        for (auto& key : object->keys()) {
            if (key != "type"_s && key != "tabId"_s && key != "windowId"_s) {
                exception = "filter contains an unsupported field"_s;
                return JSValueMakeUndefined(context);
            }
        }
        if (auto value = object->getValue("type"_s); value && !value->isNull()) {
            if (value->asString() == "popup"_s)
                type = ViewType::Popup;
            else if (value->asString() == "tab"_s)
                type = ViewType::Tab;
#if USE(SUMMIT_EXTENSIONS)
            // Firefox's sidebar pages; Chrome's side panels are the same views.
            else if (value->asString() == "sidebar"_s || value->asString() == "side_panel"_s)
                type = ViewType::Sidebar;
#endif
            else {
                exception = "filter type must be popup, tab or sidebar"_s;
                return JSValueMakeUndefined(context);
            }
        }
        if (auto value = object->getValue("tabId"_s); value && !value->isNull()) {
            auto number = value->asDouble();
            tabIdentifier = number ? toWebExtensionTabIdentifier(*number) : std::nullopt;
            if (!isValid(tabIdentifier)) {
                exception = "filter tabId must be a valid tab identifier"_s;
                return JSValueMakeUndefined(context);
            }
        }
        if (auto value = object->getValue("windowId"_s); value && !value->isNull()) {
            auto number = value->asDouble();
            windowIdentifier = number ? toWebExtensionWindowIdentifier(*number) : std::nullopt;
            if (!isValid(windowIdentifier)) {
                exception = "filter windowId must be a valid window identifier"_s;
                return JSValueMakeUndefined(context);
            }
        }
    }
    auto globalContext = JSContextGetGlobalContext(context);
    Vector<Protected<JSValueRef>> retained;
    Vector<JSValueRef> views;
    const auto append = [&](WebPage& page) {
        auto value = toWindowObject(context, page);
        if (!JSValueIsUndefined(context, value)) {
            retained.append(Protected<JSValueRef>(globalContext, value));
            views.append(value);
        }
    };
    Ref extensionContext = this->extensionContext();
    if (!type && !tabIdentifier && !windowIdentifier) {
        if (RefPtr page = extensionContext->backgroundPage())
            append(*page);
    }
    if (!type || type == ViewType::Popup) {
        for (auto& page : extensionContext->popupPages(tabIdentifier, windowIdentifier))
            append(page);
    }
    if (!type || type == ViewType::Tab) {
        for (auto& page : extensionContext->tabPages(tabIdentifier, windowIdentifier))
            append(page);
    }
#if USE(SUMMIT_EXTENSIONS)
    // Sidebar and side panel pages: the extension's other top-level pages,
    // which belong to no tab (so a tabId filter leaves them out).
    if ((!type || type == ViewType::Sidebar) && !tabIdentifier && !windowIdentifier) {
        auto popups = extensionContext->popupPages();
        auto tabs = extensionContext->tabPages();
        RefPtr background = extensionContext->backgroundPage();
        WebCore::Page::forEachPage([&](WebCore::Page& corePage) {
            RefPtr page = WebPage::fromCorePage(corePage);
            if (!page || page == background || extensionContext->isOffscreenPage(*page))
                return;
            if (!extensionContext->isURLForThisExtension(page->mainWebFrame().url()))
                return;
            auto contains = [&](auto& pages) {
                return pages.containsIf([&](auto& entry) { return entry.ptr() == page.get(); });
            };
            if (!contains(popups) && !contains(tabs))
                append(*page);
        });
    }
#endif
    return JSObjectMakeArray(context, views.size(), views.span().data(), nullptr);
}

#if USE(SUMMIT_EXTENSIONS)
JSValueRef WebExtensionAPIExtension::lastErrorHaiku()
{
    return runtime().lastErrorValue();
}

JSValueRef WebExtensionAPIExtension::getExtensionTabs(JSContextRef context, double windowId)
{
    Ref filter = JSON::Object::create();
    filter->setString("type"_s, "tab"_s);
    if (std::isfinite(windowId) && windowId >= 0)
        filter->setDouble("windowId"_s, windowId);
    String exception;
    return getViews(context, filter.ptr(), exception);
}

// sendRequest() is sendMessage() to onRequest: a callback gets the answer, or
// undefined with lastError set when nothing listens.
void WebExtensionAPIExtension::sendRequest(WebPageProxyIdentifier webPageProxyIdentifier, WebFrame& frame, const String& extensionID, const String& requestJSON, Ref<WebExtensionCallbackHandler>&& callback, String& outExceptionString)
{
    if (requestJSON.length() > webExtensionMaxMessageLength) {
        outExceptionString = toErrorString(nullString(), "request"_s, "it exceeded the maximum allowed length"_s);
        return;
    }
    auto documentIdentifier = toDocumentIdentifier(frame);
    if (!documentIdentifier) {
        outExceptionString = toErrorString(nullString(), nullString(), "an unexpected error occured"_s);
        return;
    }
    WebExtensionMessageSenderParameters senderParameters {
        extensionContext().uniqueIdentifier(),
        std::nullopt,
        toWebExtensionFrameIdentifier(frame),
        webPageProxyIdentifier,
        contentWorldType(),
        frame.url(),
        documentIdentifier.value(),
        std::nullopt, // windowIdentifier
        false, // usesStructuredCloneMessageSerialization: requests are JSON
    };
    senderParameters.isExtensionRequest = true;
    bool userGesture = WebCore::UserGestureIndicator::processingUserGesture();
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::RuntimeSendMessage(extensionID, WebExtensionMessage { String { requestJSON } }, senderParameters, userGesture), [callback = WTF::move(callback)](std::expected<WebExtensionMessage, WebExtensionError>&& result) {
        if (!result) {
            callback->reportError(result.error());
            return;
        }
        callback->call(result->toJSValue(callback->globalContext()));
    }, extensionContext().identifier());
}

WebExtensionAPIEvent& WebExtensionAPIExtension::onRequest()
{
    if (!m_onRequest)
        m_onRequest = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::RuntimeOnMessage);
    return *m_onRequest;
}

WebExtensionAPIEvent& WebExtensionAPIExtension::onRequestExternal()
{
    if (!m_onRequestExternal)
        m_onRequestExternal = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::RuntimeOnMessageExternal);
    return *m_onRequestExternal;
}
#endif

bool WebExtensionAPIExtension::isInIncognitoContext(WebPage& page)
{
    if (extensionContext().isURLForThisExtension(page.mainWebFrame().url()))
        return false;
    if (page.sessionID() == extensionContext().defaultSessionID())
        return false;
    return page.usesEphemeralSession();
}

void WebExtensionAPIExtension::isAllowedFileSchemeAccess(Ref<WebExtensionCallbackHandler>&& callback)
{
    if (!isForMainWorld()) {
        callback->reportError("this API is available only in extension pages"_s);
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::ExtensionIsAllowedFileSchemeAccess(),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](bool allowed) {
            callback->call(JSValueMakeBoolean(callback->globalContext(), allowed));
        }, extensionContext().identifier());
}

void WebExtensionAPIExtension::isAllowedIncognitoAccess(Ref<WebExtensionCallbackHandler>&& callback)
{
    if (!isForMainWorld()) {
        callback->reportError("this API is available only in extension pages"_s);
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::ExtensionIsAllowedIncognitoAccess(),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](bool allowed) {
            callback->call(JSValueMakeBoolean(callback->globalContext(), allowed));
        }, extensionContext().identifier());
}

} // namespace WebKit
#endif
