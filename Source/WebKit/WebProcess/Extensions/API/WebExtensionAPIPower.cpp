/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIPower.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "WebExtensionAPINamespacesHaiku.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"

namespace WebKit {

void WebExtensionAPIPower::requestKeepAwake(const String& level, String& exception)
{
    if (level != "system"_s && level != "display"_s) {
        exception = toErrorString(nullString(), "level"_s, "it must be 'system' or 'display'"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    arguments->setString("level"_s, level);
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), "power.requestKeepAwake"_s, WTF::move(arguments), [](auto&&) { });
}

void WebExtensionAPIPower::releaseKeepAwake()
{
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), "power.releaseKeepAwake"_s, JSON::Object::create(), [](auto&&) { });
}

void WebExtensionAPIPower::reportActivity(Ref<WebExtensionCallbackHandler>&& callback)
{
    // ChromeOS's: it resets the idle timers there. Nothing to do here.
    callback->call();
}

RefPtr<JSON::Object> WebExtensionAPIPower::levels()
{
    Ref object = JSON::Object::create();
    object->setString("SYSTEM"_s, "system"_s);
    object->setString("DISPLAY"_s, "display"_s);
    return object;
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
