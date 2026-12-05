/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIClipboardHaiku.h"
#include "WebExtensionAPIObject.h"

namespace WebKit {

// Firefox's clipboard namespace (clipboardWrite, Firefox packages): the
// image goes to the clipboard through navigator.clipboard.write(), which
// the clipboardWrite permission allows in extension pages (#362).
class WebExtensionAPIClipboardHaiku final : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIClipboardHaiku, clipboardHaiku, clipboard);

public:
    JSValueRef setImageData(JSContextRef, JSValueRef imageData, const String& imageType);
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIClipboardHaiku, clipboardHaiku);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
