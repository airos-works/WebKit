/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPISystem.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include "WebExtensionAPISystemDisplay.h"
#include "WebExtensionAPISystemInfoHaiku.h"
#include "WebExtensionAPISystemStorage.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.system: each member needs its own permission (system.cpu, ...).
class WebExtensionAPISystem : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPISystem, system, system);

public:
    bool isPropertyAllowed(const ASCIILiteral& name, WebPage*);
    WebExtensionAPISystemInfoHaiku& cpu();
    WebExtensionAPISystemInfoHaiku& memory();
    WebExtensionAPISystemStorage& storage();
    WebExtensionAPISystemDisplay& display();

private:
    RefPtr<WebExtensionAPISystemInfoHaiku> m_cpu;
    RefPtr<WebExtensionAPISystemInfoHaiku> m_memory;
    RefPtr<WebExtensionAPISystemStorage> m_storage;
    RefPtr<WebExtensionAPISystemDisplay> m_display;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPISystem, system);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
