/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIDeclarativeContent.h"
#include "WebExtensionAPIDeclarativeContentEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.declarativeContent. The rules live in the UI process
// (WebExtensionContextAPINamespacesHaiku.cpp), which matches them against
// tabs and applies their actions; the conditions and actions here are plain
// objects with Chrome's instanceType, made by these constructors.
class WebExtensionAPIDeclarativeContent : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIDeclarativeContent, declarativeContent, declarativeContent);

public:
    WebExtensionAPIDeclarativeContentEvent& onPageChanged();

    JSValueRef pageStateMatcher(JSContextRef);
    JSValueRef showAction(JSContextRef);
    JSValueRef showPageAction(JSContextRef);
    JSValueRef setIcon(JSContextRef);
    JSValueRef requestContentScript(JSContextRef);

    RefPtr<JSON::Object> pageStateMatcherInstanceType();
    RefPtr<JSON::Object> showActionInstanceType();
    RefPtr<JSON::Object> showPageActionInstanceType();
    RefPtr<JSON::Object> setIconInstanceType();
    RefPtr<JSON::Object> requestContentScriptInstanceType();

private:
    RefPtr<WebExtensionAPIDeclarativeContentEvent> m_onPageChanged;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIDeclarativeContent, declarativeContent);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
