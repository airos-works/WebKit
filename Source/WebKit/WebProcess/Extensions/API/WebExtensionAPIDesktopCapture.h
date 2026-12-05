/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIDesktopCapture.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.desktopCapture.
class WebExtensionAPIDesktopCapture : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIDesktopCapture, desktopCapture, desktopCapture);

public:
    double chooseDesktopMedia(JSValueRef sources, JSValueRef targetTab, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void cancelChooseDesktopMedia(double requestIdentifier);
    RefPtr<JSON::Object> desktopCaptureSourceTypes();
    RefPtr<JSON::Object> systemAudioPreferences();
    RefPtr<JSON::Object> selfCapturePreferences();
    RefPtr<JSON::Object> windowAudioPreferences();
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIDesktopCapture, desktopCapture);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
