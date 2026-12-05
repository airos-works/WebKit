/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPINamespacesHaiku.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionWrapper.h"
#include "MessageSenderInlines.h"
#include "WebExtensionAPIBrowserSettings.h"
#include "WebExtensionAPICaptivePortal.h"
#include "WebExtensionAPIFontSettings.h"
#include "WebExtensionAPINamespace.h"
#include "WebExtensionAPIReadingList.h"
#include "WebExtensionAPISystem.h"
#include "WebExtensionAPITts.h"
#include "WebExtensionAPITabCapture.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"

namespace WebKit {

void sendExtensionNamespaceMessageHaiku(WebExtensionContextIdentifier context, const String& method, Ref<JSON::Object>&& arguments, Function<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::SidebarActionHaiku(method, arguments->toJSONString()),
        [completion = WTF::move(completion)](std::expected<String, WebExtensionError>&& result) mutable {
            completion(WTF::move(result));
        }, context);
}

void sendExtensionNamespaceMessageHaiku(WebExtensionContextIdentifier context, const String& method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&& callback)
{
    sendExtensionNamespaceMessageHaiku(context, method, WTF::move(arguments), [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
        if (!result) {
            callback->reportError(result.error());
            return;
        }
        if (result->isEmpty() || *result == "null"_s) {
            callback->call();
            return;
        }
        auto context = callback->globalContext();
        Protected<JSValueRef> value(context, fromJSON(context, JSON::Value::parseJSON(*result)));
        callback->call(value.get());
    });
}

RefPtr<JSON::Object> extensionNamespaceDetailsHaiku(RefPtr<JSON::Value> details, ASCIILiteral name, bool required, String& exception)
{
    if (!details || details->type() == JSON::Value::Type::Null) {
        if (required) {
            exception = toErrorString(nullString(), name, "an object is expected"_s);
            return nullptr;
        }
        return JSON::Object::create();
    }
    RefPtr object = details->asObject();
    if (!object)
        exception = toErrorString(nullString(), name, "an object is expected"_s);
    return object;
}

bool dispatchExtensionNamespaceEventHaiku(WebExtensionContextProxy& proxy, WebExtensionEventListenerType type, const String& argumentsJSON)
{
    RefPtr value = JSON::Value::parseJSON(argumentsJSON);
    RefPtr array = value ? value->asArray() : nullptr;
    auto arguments = [&] {
        Vector<String> result;
        if (array) {
            // Listeners take at most three arguments (invokeListenersWithJSONArguments).
            for (Ref argument : *array) {
                if (result.size() == 3)
                    break;
                result.append(argument->toJSONString());
            }
        }
        return result;
    };
    switch (type) {
    case WebExtensionEventListenerType::TtsOnUtteranceEventHaiku: {
        // [utterance identifier, TtsEvent, deliver?]: for the tts object that spoke.
        if (!array || array->length() < 2)
            return true;
        bool deliver = array->length() < 3 || array->get(2)->asBoolean().value_or(true);
        auto identifier = array->get(0)->asDouble();
        RefPtr event = array->get(1)->asObject();
        if (!identifier || !event)
            return true;
        proxy.enumerateNamespaceObjects([&](auto& namespaceObject) {
            if (RefPtr tts = namespaceObject.ttsIfCreated())
                tts->dispatchUtteranceEvent(static_cast<uint64_t>(*identifier), *event, deliver);
        });
        return true;
    }
    case WebExtensionEventListenerType::TtsOnVoicesChangedHaiku:
        proxy.enumerateNamespaceObjects([&](auto& namespaceObject) {
            namespaceObject.tts().onVoicesChanged().invokeListenersWithJSONArguments(arguments());
        });
        return true;
    case WebExtensionEventListenerType::ReadingListOnEntryAddedHaiku:
    case WebExtensionEventListenerType::ReadingListOnEntryRemovedHaiku:
    case WebExtensionEventListenerType::ReadingListOnEntryUpdatedHaiku:
        proxy.enumerateNamespaceObjects([&](auto& namespaceObject) {
            auto& readingList = namespaceObject.readingList();
            auto& event = type == WebExtensionEventListenerType::ReadingListOnEntryAddedHaiku ? readingList.onEntryAdded()
                : type == WebExtensionEventListenerType::ReadingListOnEntryRemovedHaiku ? readingList.onEntryRemoved() : readingList.onEntryUpdated();
            event.invokeListenersWithJSONArguments(arguments());
        });
        return true;
    case WebExtensionEventListenerType::FontSettingsOnFontChangedHaiku:
    case WebExtensionEventListenerType::FontSettingsOnDefaultFontSizeChangedHaiku:
    case WebExtensionEventListenerType::FontSettingsOnDefaultFixedFontSizeChangedHaiku:
    case WebExtensionEventListenerType::FontSettingsOnMinimumFontSizeChangedHaiku:
        proxy.enumerateNamespaceObjects([&](auto& namespaceObject) {
            auto& fonts = namespaceObject.fontSettings();
            auto& event = type == WebExtensionEventListenerType::FontSettingsOnFontChangedHaiku ? fonts.onFontChanged()
                : type == WebExtensionEventListenerType::FontSettingsOnDefaultFontSizeChangedHaiku ? fonts.onDefaultFontSizeChanged()
                : type == WebExtensionEventListenerType::FontSettingsOnDefaultFixedFontSizeChangedHaiku ? fonts.onDefaultFixedFontSizeChanged()
                : fonts.onMinimumFontSizeChanged();
            event.invokeListenersWithJSONArguments(arguments());
        });
        return true;
    case WebExtensionEventListenerType::SystemDisplayOnDisplayChangedHaiku:
        proxy.enumerateNamespaceObjects([&](auto& namespaceObject) {
            namespaceObject.system().display().onDisplayChanged().invokeListenersWithJSONArguments({ });
        });
        return true;
    case WebExtensionEventListenerType::SystemStorageOnAttachedHaiku:
    case WebExtensionEventListenerType::SystemStorageOnDetachedHaiku:
        proxy.enumerateNamespaceObjects([&](auto& namespaceObject) {
            auto& storage = namespaceObject.system().storage();
            auto& event = type == WebExtensionEventListenerType::SystemStorageOnAttachedHaiku ? storage.onAttached() : storage.onDetached();
            event.invokeListenersWithJSONArguments(arguments());
        });
        return true;
    case WebExtensionEventListenerType::BrowserSettingOnChangeHaiku: {
        // [setting name ("browserSettings.newTabPosition"), details].
        if (!array || array->length() != 2)
            return true;
        auto setting = array->get(0)->asString();
        auto details = array->get(1)->toJSONString();
        proxy.enumerateNamespaceObjects([&](auto& namespaceObject) {
            RefPtr object = setting.startsWith("captivePortal."_s) ? namespaceObject.captivePortal().settingIfCreated(setting)
                : namespaceObject.browserSettings().settingIfCreated(setting);
            if (object)
                object->onChange().invokeListenersWithJSONArguments({ details });
        });
        return true;
    }
    case WebExtensionEventListenerType::TabCaptureOnStatusChangedHaiku:
        proxy.enumerateNamespaceObjects([&](auto& namespaceObject) {
            namespaceObject.tabCapture().onStatusChanged().invokeListenersWithJSONArguments(arguments());
        });
        return true;
    case WebExtensionEventListenerType::CaptivePortalOnStateChangedHaiku:
    case WebExtensionEventListenerType::CaptivePortalOnConnectivityAvailableHaiku:
        proxy.enumerateNamespaceObjects([&](auto& namespaceObject) {
            auto& portal = namespaceObject.captivePortal();
            auto& event = type == WebExtensionEventListenerType::CaptivePortalOnStateChangedHaiku ? portal.onStateChanged() : portal.onConnectivityAvailable();
            event.invokeListenersWithJSONArguments(arguments());
        });
        return true;
    case WebExtensionEventListenerType::NeverFiresHaiku:
        return true;
    default:
        return false;
    }
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
