/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "WebExtensionContextIdentifier.h"
#include "WebExtensionError.h"
#include "WebExtensionEventListenerType.h"
#include <JavaScriptCore/JSBase.h>
#include <expected>
#include <wtf/Function.h>
#include <wtf/JSONValues.h>

namespace WebKit {

class WebExtensionCallbackHandler;
class WebExtensionContextProxy;

// The namespaces of Summit #393-#395 (tts, declarativeContent, topSites,
// readingList, power, system.*, fontSettings, pageCapture, dns,
// browserSettings, captivePortal, contentSettings, tabCapture,
// desktopCapture, and the stubs). Their calls travel in the
// SidebarActionHaiku message as "NAMESPACE.METHOD" (a new message would
// rebuild the whole engine) to WebExtensionContext::extensionNamespaceHaiku
// (WebExtensionContextAPINamespacesHaiku.cpp); the answer is JSON.
void sendExtensionNamespaceMessageHaiku(WebExtensionContextIdentifier, const String& method, Ref<JSON::Object>&& arguments, Function<void(std::expected<String, WebExtensionError>&&)>&&);
// As above; the callback gets the answer as a value, or nothing for null.
void sendExtensionNamespaceMessageHaiku(WebExtensionContextIdentifier, const String& method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&&);

// Their events arrive in DispatchHistoryEventHaiku with a JSON array of the
// listeners' arguments. False when the type is not one of theirs.
bool dispatchExtensionNamespaceEventHaiku(WebExtensionContextProxy&, WebExtensionEventListenerType, const String& argumentsJSON);

// A details object, or an empty one when none was given (undefined or null,
// unless required). Null with the exception set otherwise.
RefPtr<JSON::Object> extensionNamespaceDetailsHaiku(RefPtr<JSON::Value>, ASCIILiteral name, bool required, String& exception);

// declarativeContent.SetIcon's imageData: an ImageData, or a dictionary of
// them by size, as data URLs by size (WebExtensionAPIAction.cpp).
std::expected<Ref<JSON::Object>, String> webExtensionActionImageDataIconsHaiku(JSContextRef, JSValueRef);

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
