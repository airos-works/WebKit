/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIDebuggerHaiku.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "MessageSenderInlines.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#include <wtf/text/MakeString.h>

namespace WebKit {

// A Debuggee: {tabId}, {extensionId} or {targetId}, as in Chrome.
RefPtr<JSON::Object> WebExtensionAPIDebuggerHaiku::debuggee(RefPtr<JSON::Value> target, String& exception)
{
    RefPtr object = target ? target->asObject() : nullptr;
    if (!object) {
        exception = toErrorString(nullString(), "target"_s, "an object is expected"_s);
        return nullptr;
    }
    if (RefPtr tab = object->getValue("tabId"_s); tab && !tab->asDouble()) {
        exception = toErrorString(nullString(), "tabId"_s, "a number is expected"_s);
        return nullptr;
    }
    for (auto key : { "extensionId"_s, "targetId"_s }) {
        if (RefPtr value = object->getValue(key); value && value->asString().isNull()) {
            exception = toErrorString(nullString(), key, "a string is expected"_s);
            return nullptr;
        }
    }
    return object;
}

void WebExtensionAPIDebuggerHaiku::send(const String& method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&& callback)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::SidebarActionHaiku(makeString("debugger."_s, method), arguments->toJSONString()),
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

void WebExtensionAPIDebuggerHaiku::attach(RefPtr<JSON::Value> target, const String& requiredVersion, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Documentation: https://developer.chrome.com/docs/extensions/reference/api/debugger#method-attach
    RefPtr object = debuggee(target, exception);
    if (!object)
        return;
    Ref arguments = JSON::Object::create();
    arguments->setObject("target"_s, object.releaseNonNull());
    arguments->setString("requiredVersion"_s, requiredVersion.isNull() ? "1.3"_s : requiredVersion);
    send("attach"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIDebuggerHaiku::detach(RefPtr<JSON::Value> target, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = debuggee(target, exception);
    if (!object)
        return;
    Ref arguments = JSON::Object::create();
    arguments->setObject("target"_s, object.releaseNonNull());
    send("detach"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIDebuggerHaiku::sendCommand(RefPtr<JSON::Value> target, const String& method, RefPtr<JSON::Value> commandParams, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = debuggee(target, exception);
    if (!object)
        return;
    if (method.isEmpty()) {
        exception = toErrorString(nullString(), "method"_s, "it cannot be empty"_s);
        return;
    }
    RefPtr parameters = commandParams ? commandParams->asObject() : nullptr;
    if (commandParams && commandParams->type() != JSON::Value::Type::Null && !parameters) {
        exception = toErrorString(nullString(), "commandParams"_s, "an object is expected"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    arguments->setObject("target"_s, object.releaseNonNull());
    arguments->setString("method"_s, method);
    arguments->setObject("params"_s, parameters ? parameters.releaseNonNull() : JSON::Object::create());
    send("sendCommand"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIDebuggerHaiku::getTargets(Ref<WebExtensionCallbackHandler>&& callback)
{
    send("getTargets"_s, JSON::Object::create(), WTF::move(callback));
}

WebExtensionAPIEvent& WebExtensionAPIDebuggerHaiku::onEvent()
{
    if (!m_onEvent)
        m_onEvent = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DebuggerOnEventHaiku);
    return *m_onEvent;
}

WebExtensionAPIEvent& WebExtensionAPIDebuggerHaiku::onDetach()
{
    if (!m_onDetach)
        m_onDetach = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::DebuggerOnDetachHaiku);
    return *m_onDetach;
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
