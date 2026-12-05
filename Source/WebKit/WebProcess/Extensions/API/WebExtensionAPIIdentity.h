/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIIdentity.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.identity.launchWebAuthFlow and getRedirectURL. The sign-in page
// opens in a pop-up window; when it navigates to the extension's redirect
// address (https://<id>.chromiumapp.org/, or Firefox's forms), the UI process
// stops that navigation, closes the window and answers with the address.
// getAuthToken runs the manifest's oauth2 client through the same flow
// against Google's endpoint (WebExtensionContextBrowserCommandsHaiku.cpp).
class WebExtensionAPIIdentity : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIIdentity, identity, identity);

public:
    String getRedirectURL(const String& path);
    void launchWebAuthFlow(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void getAuthToken(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void removeCachedAuthToken(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void clearAllCachedAuthTokens(Ref<WebExtensionCallbackHandler>&&);
    void getProfileUserInfo(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&&);
    void getAccounts(Ref<WebExtensionCallbackHandler>&&);
    WebExtensionAPIEvent& onSignInChanged();

private:
    RefPtr<WebExtensionAPIEvent> m_onSignInChanged;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIIdentity, identity);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
