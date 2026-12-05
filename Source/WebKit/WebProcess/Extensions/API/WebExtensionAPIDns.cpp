/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIDns.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionWrapper.h"
#include "WebExtensionAPINamespacesHaiku.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include <wtf/text/MakeString.h>

namespace WebKit {

void WebExtensionAPIDns::resolve(JSContextRef context, const String& hostname, JSValueRef flags, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    static constexpr std::array known { "allow_name_collisions"_s, "bypass_cache"_s, "canonical_name"_s, "disable_ipv4"_s,
        "disable_ipv6"_s, "disable_trr"_s, "offline"_s, "priority_low"_s, "priority_medium"_s, "speculate"_s };
    Ref list = JSON::Array::create();
    if (flags && !JSValueIsUndefined(context, flags) && !JSValueIsNull(context, flags)) {
        RefPtr json = JSValueIsArray(context, flags) ? fromJSValue(context, flags) : nullptr;
        RefPtr array = json ? json->asArray() : nullptr;
        if (!array) {
            exception = toErrorString(nullString(), "flags"_s, "an array of strings is expected"_s);
            return;
        }
        for (auto& entry : *array) {
            auto flag = entry->asString();
            if (std::ranges::find(known, flag) == known.end()) {
                exception = toErrorString(nullString(), "flags"_s, makeString("'"_s, flag, "' is not a resolve flag"_s));
                return;
            }
            list->pushString(flag);
        }
    }
    Ref arguments = JSON::Object::create();
    arguments->setString("hostname"_s, hostname);
    arguments->setArray("flags"_s, WTF::move(list));
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), "dns.resolve"_s, WTF::move(arguments), WTF::move(callback));
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
