/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPISidebarActionHaiku.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "MessageSenderInlines.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#include <wtf/text/MakeString.h>

namespace WebKit {

// details: tabId, windowId (Firefox), and the method's own member. The
// answer is JSON: null, a boolean or a string.
void WebExtensionAPISidebarActionHaiku::send(const String& method, RefPtr<JSON::Value> details, bool detailsRequired, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = details ? details->asObject() : nullptr;
    if ((details && details->type() != JSON::Value::Type::Null && !object) || (detailsRequired && !object)) {
        exception = toErrorString(nullString(), "details"_s, "an object is expected"_s);
        return;
    }
    Ref arguments = object ? object.releaseNonNull() : JSON::Object::create();
    for (auto key : { "tabId"_s, "windowId"_s }) {
        if (RefPtr value = arguments->getValue(key); value && value->type() != JSON::Value::Type::Null && !value->asDouble()) {
            exception = toErrorString(nullString(), key, "a number is expected"_s);
            return;
        }
    }
    auto name = m_sidePanel ? makeString("sidePanel."_s, method) : method;
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::SidebarActionHaiku(name, arguments->toJSONString()),
        [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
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
        }, extensionContext().identifier());
}

void WebExtensionAPISidebarActionHaiku::open(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Firefox's takes nothing (the front window), Chrome's {windowId, tabId}.
    send("open"_s, m_sidePanel ? options : nullptr, false, WTF::move(callback), exception);
}

void WebExtensionAPISidebarActionHaiku::close(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("close"_s, m_sidePanel ? options : nullptr, false, WTF::move(callback), exception);
}

void WebExtensionAPISidebarActionHaiku::toggle(Ref<WebExtensionCallbackHandler>&& callback)
{
    String ignored;
    send("toggle"_s, nullptr, false, WTF::move(callback), ignored);
}

void WebExtensionAPISidebarActionHaiku::isOpen(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("isOpen"_s, details, false, WTF::move(callback), exception);
}

void WebExtensionAPISidebarActionHaiku::setPanel(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("setPanel"_s, details, true, WTF::move(callback), exception);
}

void WebExtensionAPISidebarActionHaiku::getPanel(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("getPanel"_s, details, false, WTF::move(callback), exception);
}

void WebExtensionAPISidebarActionHaiku::setTitle(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("setTitle"_s, details, true, WTF::move(callback), exception);
}

void WebExtensionAPISidebarActionHaiku::getTitle(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("getTitle"_s, details, false, WTF::move(callback), exception);
}

void WebExtensionAPISidebarActionHaiku::setIcon(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // {path (a string or {size: path}), windowId?, tabId?}; the browser draws
    // it in the sidebar's header (WebExtensionContextUIHaiku.cpp). imageData
    // is not drawn.
    RefPtr object = details ? details->asObject() : nullptr;
    if (!object) {
        exception = toErrorString(nullString(), "details"_s, "an object is expected"_s);
        return;
    }
    if (RefPtr path = object->getValue("path"_s); path && path->type() != JSON::Value::Type::Null && path->asString().isNull() && !path->asObject()) {
        exception = toErrorString(nullString(), "path"_s, "a string or an object is expected"_s);
        return;
    }
    // Relative paths are the extension's root's (as Firefox resolves them).
    if (auto path = object->getString("path"_s); !path.isEmpty() && !path.startsWith('/') && !path.startsWith("data:"_s))
        object->setString("path"_s, makeString('/', path));
    if (RefPtr paths = object->getObject("path"_s)) {
        for (auto& key : paths->keys()) {
            if (auto path = paths->getString(key); !path.isEmpty() && !path.startsWith('/') && !path.startsWith("data:"_s))
                paths->setString(key, makeString('/', path));
        }
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::SidebarActionHaiku("summit.sidebarAction.setIcon"_s, object->toJSONString()),
        [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            callback->call();
        }, extensionContext().identifier());
}

// Chrome's sidePanel.getLayout: {side: "left" or "right"}.
void WebExtensionAPISidebarActionHaiku::getLayout(Ref<WebExtensionCallbackHandler>&& callback)
{
    if (!m_sidePanel) {
        callback->reportError("sidebarAction.getLayout() is not a function"_s);
        return;
    }
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::SidebarActionHaiku("summit.sidePanel.getLayout"_s, "{}"_s),
        [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            auto context = callback->globalContext();
            Protected<JSValueRef> value(context, JSValueMakeFromJSONString(context, toJSString(*result).get()));
            callback->call(value.get());
        }, extensionContext().identifier());
}

WebExtensionAPIEvent& WebExtensionAPISidebarActionHaiku::onOpened()
{
    if (!m_onOpened)
        m_onOpened = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::SidePanelOnOpenedHaiku);
    return *m_onOpened;
}

WebExtensionAPIEvent& WebExtensionAPISidebarActionHaiku::onClosed()
{
    if (!m_onClosed)
        m_onClosed = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::SidePanelOnClosedHaiku);
    return *m_onClosed;
}

void WebExtensionAPISidebarActionHaiku::setOptions(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("setOptions"_s, options, true, WTF::move(callback), exception);
}

void WebExtensionAPISidebarActionHaiku::getOptions(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("getOptions"_s, options, false, WTF::move(callback), exception);
}

void WebExtensionAPISidebarActionHaiku::setPanelBehavior(RefPtr<JSON::Value> behavior, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("setPanelBehavior"_s, behavior, true, WTF::move(callback), exception);
}

void WebExtensionAPISidebarActionHaiku::getPanelBehavior(Ref<WebExtensionCallbackHandler>&& callback)
{
    String ignored;
    send("getPanelBehavior"_s, nullptr, false, WTF::move(callback), ignored);
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
