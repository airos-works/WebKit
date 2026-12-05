/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIFind.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "WebExtensionAPITabs.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include <wtf/JSONValues.h>

namespace WebKit {
// Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/find

// The options object, or none.
static RefPtr<JSON::Object> optionsObject(const RefPtr<JSON::Value>& options, String& exception)
{
    if (!options || options->type() == JSON::Value::Type::Null)
        return JSON::Object::create();
    RefPtr object = options->asObject();
    if (!object)
        exception = toErrorString(nullString(), "options"_s, "an object is expected"_s);
    return object;
}

void WebExtensionAPIFind::find(const String& queryphrase, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = optionsObject(options, exception);
    if (!object)
        return;
    Ref arguments = JSON::Object::create();
    arguments->setString("queryphrase"_s, queryphrase);
    arguments->setObject("options"_s, object.releaseNonNull());
    sendTabsExtraMessageHaiku(extensionContext().identifier(), "find.find"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIFind::highlightResults(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = optionsObject(options, exception);
    if (!object)
        return;
    Ref arguments = JSON::Object::create();
    arguments->setObject("options"_s, object.releaseNonNull());
    sendTabsExtraMessageHaiku(extensionContext().identifier(), "find.highlightResults"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIFind::removeHighlighting(double tabID, Ref<WebExtensionCallbackHandler>&& callback, String&)
{
    Ref options = JSON::Object::create();
    if (std::isfinite(tabID))
        options->setDouble("tabId"_s, tabID);
    Ref arguments = JSON::Object::create();
    arguments->setObject("options"_s, WTF::move(options));
    sendTabsExtraMessageHaiku(extensionContext().identifier(), "find.removeHighlighting"_s, WTF::move(arguments), WTF::move(callback));
}
}
#endif
