/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WK_WEB_EXTENSIONS)
#include "WebExtensionCookieParameters.h"
#include "WebExtensionPackageFamily.h"
#include "WebExtensionTabIdentifier.h"
#include <JavaScriptCore/JavaScript.h>
#include <WebCore/CookieChange.h>
#include <pal/SessionID.h>
#include <wtf/HashMap.h>
namespace WebKit {
// Store ids in the form of the package's browser (WebExtensionCookieStoreIdentifier.h).
JSValueRef toWebAPI(JSContextRef, const WebExtensionCookieParameters&, WebExtensionPackageFamily);
JSValueRef toWebAPICookieChange(JSContextRef, PAL::SessionID, const WebCore::CookieChange&, WebExtensionPackageFamily);
JSValueRef toWebAPICookieRemoval(JSContextRef, const URL&, const WebExtensionCookieParameters&, WebExtensionPackageFamily);
JSValueRef toWebAPI(JSContextRef, const Vector<WebExtensionCookieParameters>&, WebExtensionPackageFamily);
JSValueRef toWebAPI(JSContextRef, const HashMap<PAL::SessionID, Vector<WebExtensionTabIdentifier>>&, PAL::SessionID ownSession, WebExtensionPackageFamily);
}
#endif
