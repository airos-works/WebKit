/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPISystemStorage.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.system.storage: the computer's volumes.
class WebExtensionAPISystemStorage : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPISystemStorage, systemStorage, storage);

public:
    void getInfo(Ref<WebExtensionCallbackHandler>&&);
    void ejectDevice(const String& id, Ref<WebExtensionCallbackHandler>&&);
    void getAvailableCapacity(const String& id, Ref<WebExtensionCallbackHandler>&&);
    RefPtr<JSON::Object> storageUnitTypes();
    RefPtr<JSON::Object> ejectDeviceResultCodes();
    WebExtensionAPIEvent& onAttached();
    WebExtensionAPIEvent& onDetached();

private:
    RefPtr<WebExtensionAPIEvent> m_onAttached;
    RefPtr<WebExtensionAPIEvent> m_onDetached;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPISystemStorage, systemStorage);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
