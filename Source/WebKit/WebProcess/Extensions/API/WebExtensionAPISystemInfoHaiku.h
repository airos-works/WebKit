/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPISystemInfoHaiku.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.system.cpu and chrome.system.memory (the NAMESPACE browser command,
// namespace "system", method "cpu.getInfo" or "memory.getInfo").
class WebExtensionAPISystemInfoHaiku : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPISystemInfoHaiku, systemInfoHaiku, info);

public:
    WebExtensionAPISystemInfoHaiku(WebExtensionAPIObject& parent, ASCIILiteral name)
        : WebExtensionAPIObject(parent)
        , m_name(name)
    {
        setPropertyPath(name, &parent);
    }

    void getInfo(Ref<WebExtensionCallbackHandler>&&);

private:
    ASCIILiteral m_name;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPISystemInfoHaiku, systemInfoHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
