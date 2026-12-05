/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "JSWebExtensionAPIDownloads.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include "WebPageProxyIdentifier.h"
#include <wtf/JSONValues.h>

namespace WebKit {
class WebExtensionAPIDownloads final : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIDownloads, downloads, downloads);
public:
#if USE(SUMMIT_EXTENSIONS)
    // Enum objects and constants of Chrome's types and Firefox's schemas (WebExtensionAPIEnumsSummit.cpp).
    RefPtr<JSON::Object> enumState();
    RefPtr<JSON::Object> enumDangerType();
    RefPtr<JSON::Object> enumInterruptReason();
    RefPtr<JSON::Object> enumFilenameConflictAction();
    RefPtr<JSON::Object> enumHttpMethod();
#endif
    void download(WebPageProxyIdentifier, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void search(RefPtr<JSON::Value> query, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void cancel(double downloadIdentifier, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void erase(RefPtr<JSON::Value> query, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void open(double downloadIdentifier, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void pause(double downloadIdentifier, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void resume(double downloadIdentifier, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void removeFile(double downloadIdentifier, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void acceptDanger(double downloadIdentifier, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void setUiOptions(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getFileIcon(double downloadIdentifier, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void show(double downloadIdentifier, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void showDefaultFolder(Ref<WebExtensionCallbackHandler>&&);
    void setShelfEnabled(bool enabled, Ref<WebExtensionCallbackHandler>&&);
    void drag(double downloadIdentifier, Ref<WebExtensionCallbackHandler>&&);

    WebExtensionAPIEvent& onCreated();
    WebExtensionAPIEvent& onChanged();
    WebExtensionAPIEvent& onErased();
    WebExtensionAPIEvent& onDeterminingFilename();

    void dispatchEvent(WebExtensionEventListenerType, const String& argumentJSON);

private:
    void itemAction(ASCIILiteral action, double downloadIdentifier, const String& optionsJSON, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);

    RefPtr<WebExtensionAPIEvent> m_onCreated;
    RefPtr<WebExtensionAPIEvent> m_onChanged;
    RefPtr<WebExtensionAPIEvent> m_onErased;
    RefPtr<WebExtensionAPIEvent> m_onDeterminingFilename;
};
}
SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIDownloads, downloads);
#endif
