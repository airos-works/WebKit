/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPITopSites.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "WebExtensionAPINamespacesHaiku.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"

namespace WebKit {

void WebExtensionAPITopSites::get(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Firefox's options: limit, onePerDomain, includeBlocked, includeFavicon,
    // includePinned, includeSearchShortcuts, newtab.
    RefPtr object = extensionNamespaceDetailsHaiku(WTF::move(options), "options"_s, false, exception);
    if (!object)
        return;
    if (RefPtr limit = object->getValue("limit"_s)) {
        auto number = limit->asDouble();
        if (!number || *number < 1 || *number > 100) {
            exception = toErrorString(nullString(), "limit"_s, "it must be a number from 1 to 100"_s);
            return;
        }
    }
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), "topSites.get"_s, object.releaseNonNull(), WTF::move(callback));
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
