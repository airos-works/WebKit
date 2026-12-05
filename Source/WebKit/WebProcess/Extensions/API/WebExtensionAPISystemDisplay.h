/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPISystemDisplay.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.system.display: the screens. What only ChromeOS can do fails as
// in Chrome elsewhere.
class WebExtensionAPISystemDisplay : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPISystemDisplay, systemDisplay, display);

public:
    void getInfo(RefPtr<JSON::Value> flags, Ref<WebExtensionCallbackHandler>&&);
    void getDisplayLayout(Ref<WebExtensionCallbackHandler>&&);
    void setDisplayProperties(const String& id, RefPtr<JSON::Value> info, Ref<WebExtensionCallbackHandler>&&);
    void setDisplayLayout(JSValueRef layouts, Ref<WebExtensionCallbackHandler>&&);
    void enableUnifiedDesktop(bool) { }
    void overscanCalibrationStart(const String&) { }
    void overscanCalibrationAdjust(const String&, RefPtr<JSON::Value>) { }
    void overscanCalibrationReset(const String&) { }
    void overscanCalibrationComplete(const String&) { }
    void showNativeTouchCalibration(const String& id, Ref<WebExtensionCallbackHandler>&&);
    void startCustomTouchCalibration(const String&) { }
    void completeCustomTouchCalibration(RefPtr<JSON::Value>, RefPtr<JSON::Value>) { }
    void clearTouchCalibration(const String&) { }
    void setMirrorMode(RefPtr<JSON::Value> info, Ref<WebExtensionCallbackHandler>&&);
    RefPtr<JSON::Object> layoutPositions();
    RefPtr<JSON::Object> mirrorModes();
    RefPtr<JSON::Object> activeStates();
    WebExtensionAPIEvent& onDisplayChanged();

private:
    RefPtr<WebExtensionAPIEvent> m_onDisplayChanged;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPISystemDisplay, systemDisplay);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
