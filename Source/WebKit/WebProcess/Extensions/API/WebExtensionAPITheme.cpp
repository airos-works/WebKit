/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPITheme.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionWrapper.h"
#include "MessageSenderInlines.h"
#include "Protected.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#include <wtf/text/MakeString.h>

namespace WebKit {

// Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/theme
// The browser has one theme: the colours it reports, or the one an extension
// applied (WebExtensionContextUIHaiku.cpp). windowId is accepted; the theme
// is the same in every window.

static void sendThemeHaiku(WebExtensionContextProxy& context, const String& method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&& callback)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::SidebarActionHaiku(makeString("summit.theme."_s, method), arguments->toJSONString()),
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
            Protected<JSValueRef> value(context, JSValueMakeFromJSONString(context, toJSString(*result).get()));
            callback->call(value.get());
        }, context.identifier());
}

static bool isWindowArgumentHaiku(JSContextRef context, JSValueRef value)
{
    return value && JSValueIsNumber(context, value);
}

void WebExtensionAPITheme::getCurrent(JSContextRef context, JSValueRef windowId, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    if (windowId && !JSValueIsUndefined(context, windowId) && !JSValueIsNull(context, windowId) && !isWindowArgumentHaiku(context, windowId)) {
        exception = toErrorString(nullString(), "windowId"_s, "a number is expected"_s);
        return;
    }
    sendThemeHaiku(extensionContext(), "getCurrent"_s, JSON::Object::create(), WTF::move(callback));
}

void WebExtensionAPITheme::update(JSContextRef context, JSValueRef windowIdOrTheme, JSValueRef theme, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // update(theme) or update(windowId, theme).
    JSValueRef details = isWindowArgumentHaiku(context, windowIdOrTheme) ? theme : windowIdOrTheme;
    RefPtr value = details && JSValueIsObject(context, details) ? JSON::Value::parseJSON(toJSONString(context, details)) : nullptr;
    RefPtr object = value ? value->asObject() : nullptr;
    if (!object) {
        exception = toErrorString(nullString(), "theme"_s, "an object is expected"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    arguments->setObject("theme"_s, object.releaseNonNull());
    sendThemeHaiku(extensionContext(), "update"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPITheme::reset(JSContextRef context, JSValueRef windowId, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    if (windowId && !JSValueIsUndefined(context, windowId) && !JSValueIsNull(context, windowId) && !isWindowArgumentHaiku(context, windowId)) {
        exception = toErrorString(nullString(), "windowId"_s, "a number is expected"_s);
        return;
    }
    sendThemeHaiku(extensionContext(), "reset"_s, JSON::Object::create(), WTF::move(callback));
}

WebExtensionAPIEvent& WebExtensionAPITheme::onUpdated()
{
    if (!m_onUpdated)
        m_onUpdated = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::ThemeOnUpdatedHaiku);
    return *m_onUpdated;
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
