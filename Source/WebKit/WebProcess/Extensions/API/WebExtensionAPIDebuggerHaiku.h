/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIDebuggerHaiku.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// Chrome's debugger. Each call becomes debugger.METHOD in a
// SidebarActionHaiku message (the Haiku port's message for browser-answered
// namespaces), answered by WebExtensionContext::debuggerHaiku; the events
// come back as DispatchHistoryEventHaiku with a JSON array of the listener's
// arguments.
class WebExtensionAPIDebuggerHaiku : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIDebuggerHaiku, debuggerHaiku, debugger);

public:
#if USE(SUMMIT_EXTENSIONS)
    // Enum objects and constants of Chrome's types and Firefox's schemas (WebExtensionAPIEnumsSummit.cpp).
    RefPtr<JSON::Object> enumTargetInfoType();
    RefPtr<JSON::Object> enumDetachReason();
#endif
    void attach(RefPtr<JSON::Value> target, const String& requiredVersion, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void detach(RefPtr<JSON::Value> target, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void sendCommand(RefPtr<JSON::Value> target, const String& method, RefPtr<JSON::Value> commandParams, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getTargets(Ref<WebExtensionCallbackHandler>&&);

    WebExtensionAPIEvent& onEvent();
    WebExtensionAPIEvent& onDetach();

private:
    void send(const String& method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&&);
    static RefPtr<JSON::Object> debuggee(RefPtr<JSON::Value>, String& exception);

    RefPtr<WebExtensionAPIEvent> m_onEvent;
    RefPtr<WebExtensionAPIEvent> m_onDetach;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIDebuggerHaiku, debuggerHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
