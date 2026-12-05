/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPIBrowsingData.h"
#include "WebExtensionAPIObject.h"
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.browsingData. Every removal becomes one BrowsingDataQueryHaiku
// message, which the UI process forwards to the host browser as a
// BROWSING_DATA browser command; the browser clears its data as its own
// Clear Data does.
class WebExtensionAPIBrowsingData : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPIBrowsingData, browsingData, browsingData);

public:
    void remove(RefPtr<JSON::Value> options, RefPtr<JSON::Value> dataToRemove, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void settings(Ref<WebExtensionCallbackHandler>&&);

    void removeAppcache(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception) { removeType(options, "appcache"_s, WTF::move(callback), exception); }
    void removeCache(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception) { removeType(options, "cache"_s, WTF::move(callback), exception); }
    void removeCacheStorage(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception) { removeType(options, "cacheStorage"_s, WTF::move(callback), exception); }
    void removeCookies(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception) { removeType(options, "cookies"_s, WTF::move(callback), exception); }
    void removeDownloads(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception) { removeType(options, "downloads"_s, WTF::move(callback), exception); }
    void removeFileSystems(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception) { removeType(options, "fileSystems"_s, WTF::move(callback), exception); }
    void removeFormData(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception) { removeType(options, "formData"_s, WTF::move(callback), exception); }
    void removeHistory(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception) { removeType(options, "history"_s, WTF::move(callback), exception); }
    void removeIndexedDB(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception) { removeType(options, "indexedDB"_s, WTF::move(callback), exception); }
    void removeLocalStorage(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception) { removeType(options, "localStorage"_s, WTF::move(callback), exception); }
    void removePasswords(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception) { removeType(options, "passwords"_s, WTF::move(callback), exception); }
    void removePluginData(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception) { removeType(options, "pluginData"_s, WTF::move(callback), exception); }
    void removeServiceWorkers(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception) { removeType(options, "serviceWorkers"_s, WTF::move(callback), exception); }
    void removeWebSQL(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback, String& exception) { removeType(options, "webSQL"_s, WTF::move(callback), exception); }

private:
    void removeType(RefPtr<JSON::Value> options, ASCIILiteral type, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void removeTypes(RefPtr<JSON::Value> options, Ref<JSON::Array>&& types, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void query(const String& method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&&);
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPIBrowsingData, browsingData);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
