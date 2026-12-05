/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIDOMHaiku.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include <JavaScriptCore/JSRetainPtr.h>

namespace WebKit {

JSValueRef WebExtensionAPIDOMHaiku::openOrClosedShadowRoot(JSContextRef context, JSValueRef element)
{
    // Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/dom/openOrClosedShadowRoot
    // Elements have openOrClosedShadowRoot in extension worlds, as on Cocoa.
    if (!element || !JSValueIsObject(context, element))
        return JSValueMakeNull(context);
    JSRetainPtr name = adopt(JSStringCreateWithUTF8CString("openOrClosedShadowRoot"));
    JSValueRef value = JSObjectGetProperty(context, const_cast<JSObjectRef>(element), name.get(), nullptr);
    return value && !JSValueIsUndefined(context, value) ? value : JSValueMakeNull(context);
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
