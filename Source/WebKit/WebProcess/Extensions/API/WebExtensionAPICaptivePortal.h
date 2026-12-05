/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPICaptivePortal.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include "WebExtensionAPIBrowserSettingHaiku.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// Firefox's captivePortal.
class WebExtensionAPICaptivePortal : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPICaptivePortal, captivePortal, captivePortal);

public:
    void getState(Ref<WebExtensionCallbackHandler>&&);
    void getLastChecked(Ref<WebExtensionCallbackHandler>&&);
    WebExtensionAPIBrowserSettingHaiku& canonicalURL();
    RefPtr<WebExtensionAPIBrowserSettingHaiku> settingIfCreated(const String& fullName);
    WebExtensionAPIEvent& onStateChanged();
    WebExtensionAPIEvent& onConnectivityAvailable();

private:
    RefPtr<WebExtensionAPIBrowserSettingHaiku> m_canonicalURL;
    RefPtr<WebExtensionAPIEvent> m_onStateChanged;
    RefPtr<WebExtensionAPIEvent> m_onConnectivityAvailable;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPICaptivePortal, captivePortal);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
