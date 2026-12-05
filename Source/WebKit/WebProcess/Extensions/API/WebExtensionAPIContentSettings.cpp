/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIContentSettings.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionWrapper.h"
#include "WebExtensionAPINamespacesHaiku.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include <wtf/text/MakeString.h>

namespace WebKit {

WebExtensionAPIContentSetting& WebExtensionAPIContentSettings::setting(const String& name)
{
    return m_settings.ensure(name, [&] {
        return WebExtensionAPIContentSetting::create(*this, name);
    }).iterator->value.get();
}

static RefPtr<JSON::Object> enumObject(std::initializer_list<ASCIILiteral> values)
{
    Ref object = JSON::Object::create();
    for (auto value : values)
        object->setString(String(value).convertToASCIIUppercase(), value);
    return object;
}

RefPtr<JSON::Object> WebExtensionAPIContentSettings::scopes() { return enumObject({ "regular"_s, "incognito_session_only"_s }); }
RefPtr<JSON::Object> WebExtensionAPIContentSettings::enumAutoVerifyContentSetting() { return enumObject({ "allow"_s, "block"_s }); }
RefPtr<JSON::Object> WebExtensionAPIContentSettings::enumClipboardContentSetting() { return enumObject({ "allow"_s, "block"_s, "ask"_s }); }
RefPtr<JSON::Object> WebExtensionAPIContentSettings::enumCookiesContentSetting() { return enumObject({ "allow"_s, "block"_s, "session_only"_s }); }
RefPtr<JSON::Object> WebExtensionAPIContentSettings::enumImagesContentSetting() { return enumObject({ "allow"_s, "block"_s }); }
RefPtr<JSON::Object> WebExtensionAPIContentSettings::enumJavascriptContentSetting() { return enumObject({ "allow"_s, "block"_s }); }
RefPtr<JSON::Object> WebExtensionAPIContentSettings::enumLocationContentSetting() { return enumObject({ "allow"_s, "block"_s, "ask"_s }); }
RefPtr<JSON::Object> WebExtensionAPIContentSettings::enumPluginsContentSetting() { return enumObject({ "block"_s }); }
RefPtr<JSON::Object> WebExtensionAPIContentSettings::enumPopupsContentSetting() { return enumObject({ "allow"_s, "block"_s }); }
RefPtr<JSON::Object> WebExtensionAPIContentSettings::enumNotificationsContentSetting() { return enumObject({ "allow"_s, "block"_s, "ask"_s }); }
RefPtr<JSON::Object> WebExtensionAPIContentSettings::enumFullscreenContentSetting() { return enumObject({ "allow"_s }); }
RefPtr<JSON::Object> WebExtensionAPIContentSettings::enumMouselockContentSetting() { return enumObject({ "allow"_s }); }
RefPtr<JSON::Object> WebExtensionAPIContentSettings::enumMicrophoneContentSetting() { return enumObject({ "allow"_s, "block"_s, "ask"_s }); }
RefPtr<JSON::Object> WebExtensionAPIContentSettings::enumCameraContentSetting() { return enumObject({ "allow"_s, "block"_s, "ask"_s }); }
RefPtr<JSON::Object> WebExtensionAPIContentSettings::enumSoundContentSetting() { return enumObject({ "allow"_s, "block"_s }); }
RefPtr<JSON::Object> WebExtensionAPIContentSettings::enumPpapiBrokerContentSetting() { return enumObject({ "block"_s }); }
RefPtr<JSON::Object> WebExtensionAPIContentSettings::enumMultipleAutomaticDownloadsContentSetting() { return enumObject({ "allow"_s, "block"_s, "ask"_s }); }

void WebExtensionAPIContentSetting::send(ASCIILiteral operation, RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = extensionNamespaceDetailsHaiku(WTF::move(details), "details"_s, true, exception);
    if (!object)
        return;
    Ref arguments = JSON::Object::create();
    arguments->setString("setting"_s, m_name);
    arguments->setObject("details"_s, object.releaseNonNull());
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), makeString("contentSettings."_s, operation), WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPIContentSetting::get(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("get"_s, WTF::move(details), WTF::move(callback), exception);
}

void WebExtensionAPIContentSetting::set(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("set"_s, WTF::move(details), WTF::move(callback), exception);
}

void WebExtensionAPIContentSetting::clear(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    send("clear"_s, WTF::move(details), WTF::move(callback), exception);
}

void WebExtensionAPIContentSetting::getResourceIdentifiers(Ref<WebExtensionCallbackHandler>&& callback)
{
    // Only plugins had resource identifiers in Chrome; none here.
    callback->call();
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
