/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionWindowQueryParser.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
namespace WebKit {
std::expected<WebExtensionWindowQuery, String> parseWebExtensionWindowQuery(const JSON::Value* value, WebExtensionWindowQueryKind kind)
{
    WebExtensionWindowQuery result;
    if (!value)
        return result;
    RefPtr object = value->asObject();
    if (!object)
        return std::unexpected(String("window options must be an object"_s));
    for (auto& key : object->keys()) {
        Ref entry = object->getValue(key).releaseNonNull();
        if (key == "populate"_s && kind == WebExtensionWindowQueryKind::Get) {
            auto populate = entry->asBoolean();
            if (!populate)
                return std::unexpected(String("populate must be a boolean"_s));
            result.populate = *populate ? WebExtensionWindow::PopulateTabs::Yes : WebExtensionWindow::PopulateTabs::No;
        } else if (key == "windowTypes"_s) {
            // Chrome's and Firefox's types; Summit has no panel, app or
            // devtools windows, so those (and an empty list) match none.
            RefPtr types = entry->asArray();
            if (!types)
                return std::unexpected(String("windowTypes must be an array"_s));
            result.types = { };
            for (auto& type : *types) {
                auto name = type->asString();
                if (name == "normal"_s)
                    result.types.add(WebExtensionWindowTypeFilter::Normal);
                else if (name == "popup"_s)
                    result.types.add(WebExtensionWindowTypeFilter::Popup);
                else if (name != "panel"_s && name != "app"_s && name != "devtools"_s)
                    return std::unexpected(String("windowTypes must contain only 'normal', 'popup', 'panel', 'app' or 'devtools'"_s));
            }
        } else
            return std::unexpected(String("unsupported window option"_s));
    }
    return result;
}
}
#endif
