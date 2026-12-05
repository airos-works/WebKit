/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIPageCapture.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionWrapper.h"
#include "WebExtensionAPINamespacesHaiku.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include <JavaScriptCore/JSObjectRef.h>
#include <JavaScriptCore/JSTypedArray.h>
#include <wtf/text/Base64.h>

namespace WebKit {

// new Blob([bytes], { type }) in the caller's global object.
static JSValueRef makeBlob(JSContextRef context, std::span<const uint8_t> bytes, const String& type)
{
    JSValueRef exception = nullptr;
    JSObjectRef global = JSContextGetGlobalObject(context);
    JSValueRef constructor = JSObjectGetProperty(context, global, toJSString("Blob"_s).get(), &exception);
    if (exception || !constructor || !JSValueIsObject(context, constructor))
        return nullptr;
    JSObjectRef array = JSObjectMakeTypedArray(context, kJSTypedArrayTypeUint8Array, bytes.size(), &exception);
    if (exception || !array)
        return nullptr;
    Protected<JSValueRef> protectedArray(JSContextGetGlobalContext(context), array);
    if (!bytes.empty()) {
        void* data = JSObjectGetTypedArrayBytesPtr(context, array, &exception);
        if (exception || !data)
            return nullptr;
        memcpySpan(unsafeMakeSpan(static_cast<uint8_t*>(data), bytes.size()), bytes);
    }
    JSValueRef parts[] = { array };
    JSObjectRef partsArray = JSObjectMakeArray(context, 1, parts, &exception);
    if (exception || !partsArray)
        return nullptr;
    Protected<JSValueRef> protectedParts(JSContextGetGlobalContext(context), partsArray);
    JSObjectRef options = JSObjectMake(context, nullptr, nullptr);
    Protected<JSValueRef> protectedOptions(JSContextGetGlobalContext(context), options);
    JSObjectSetProperty(context, options, toJSString("type"_s).get(), toJSValueRef(context, type), kJSPropertyAttributeNone, nullptr);
    JSValueRef arguments[] = { partsArray, options };
    JSObjectRef blob = JSObjectCallAsConstructor(context, JSValueToObject(context, constructor, nullptr), 2, arguments, &exception);
    return exception ? nullptr : blob;
}

void WebExtensionAPIPageCapture::saveAsMHTML(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = extensionNamespaceDetailsHaiku(WTF::move(details), "details"_s, true, exception);
    if (!object)
        return;
    auto tab = object->getDouble("tabId"_s);
    if (!tab) {
        exception = toErrorString(nullString(), "tabId"_s, "a number is expected"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    arguments->setDouble("tabId"_s, *tab);
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), "pageCapture.saveAsMHTML"_s, WTF::move(arguments),
        [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                callback->reportError(result.error());
                return;
            }
            RefPtr value = JSON::Value::parseJSON(*result);
            RefPtr answer = value ? value->asObject() : nullptr;
            auto bytes = answer ? base64Decode(answer->getString("data"_s)) : std::nullopt;
            if (!bytes) {
                callback->reportError("The page could not be saved."_s);
                return;
            }
            auto context = callback->globalContext();
            JSValueRef blob = makeBlob(context, bytes->span(), answer->getString("type"_s));
            if (!blob) {
                callback->reportError("The page could not be saved."_s);
                return;
            }
            Protected<JSValueRef> protectedBlob(context, blob);
            callback->call(blob);
        });
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
