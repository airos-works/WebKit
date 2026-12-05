/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIContentSetting.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// A content setting: sent as "contentSettings.get" (set, clear,
// getResourceIdentifiers) with its name.
class WebExtensionAPIContentSetting : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIContentSetting, contentSetting, setting);

public:
    WebExtensionAPIContentSetting(WebExtensionAPIObject& parent, const String& name)
        : WebExtensionAPIObject(parent)
        , m_name(name)
    {
        setPropertyPath(name, &parent);
    }

    void get(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void set(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void clear(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getResourceIdentifiers(Ref<WebExtensionCallbackHandler>&&);

private:
    void send(ASCIILiteral operation, RefPtr<JSON::Value>, Ref<WebExtensionCallbackHandler>&&, String& exception);
    String m_name;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIContentSetting, contentSetting);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
