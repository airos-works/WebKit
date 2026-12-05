/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPITts.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionWrapper.h"
#include "WebExtensionAPINamespacesHaiku.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include <JavaScriptCore/JSStringRef.h>
#include <wtf/CryptographicallyRandomNumber.h>

namespace WebKit {

static constexpr std::array ttsEventTypes { "start"_s, "end"_s, "word"_s, "sentence"_s, "marker"_s, "interrupted"_s, "cancelled"_s, "error"_s, "pause"_s, "resume"_s };

RefPtr<JSON::Object> WebExtensionAPITts::eventTypes()
{
    Ref object = JSON::Object::create();
    for (auto type : ttsEventTypes)
        object->setString(String(type).convertToASCIIUppercase(), type);
    return object;
}

RefPtr<JSON::Object> WebExtensionAPITts::voiceGenders()
{
    Ref object = JSON::Object::create();
    object->setString("MALE"_s, "male"_s);
    object->setString("FEMALE"_s, "female"_s);
    return object;
}

WebExtensionAPIEvent& WebExtensionAPITts::onVoicesChanged()
{
    if (!m_onVoicesChanged)
        m_onVoicesChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TtsOnVoicesChangedHaiku);
    return *m_onVoicesChanged;
}

static JSValueRef propertyOf(JSContextRef context, JSObjectRef object, ASCIILiteral name)
{
    return JSObjectGetProperty(context, object, toJSString(String(name)).get(), nullptr);
}

void WebExtensionAPITts::speak(WebCore::FrameIdentifier frame, JSContextRef context, const String& utterance, JSValueRef options, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    // Chrome's limit (kSpeechMaxUtteranceLength).
    if (utterance.length() > 32768) {
        exception = toErrorString(nullString(), "utterance"_s, "it is longer than 32768 characters"_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    arguments->setString("utterance"_s, utterance);
    RefPtr<WebExtensionCallbackHandler> onEvent;
    if (options && !JSValueIsUndefined(context, options) && !JSValueIsNull(context, options)) {
        if (!JSValueIsObject(context, options) || isFunction(context, options)) {
            exception = toErrorString(nullString(), "options"_s, "an object is expected"_s);
            return;
        }
        JSObjectRef object = JSValueToObject(context, options, nullptr);
        struct Option {
            ASCIILiteral name;
            JSON::Value::Type type;
        };
        static constexpr std::array known {
            Option { "enqueue"_s, JSON::Value::Type::Boolean }, Option { "voiceName"_s, JSON::Value::Type::String },
            Option { "extensionId"_s, JSON::Value::Type::String }, Option { "lang"_s, JSON::Value::Type::String },
            Option { "gender"_s, JSON::Value::Type::String }, Option { "rate"_s, JSON::Value::Type::Double },
            Option { "pitch"_s, JSON::Value::Type::Double }, Option { "volume"_s, JSON::Value::Type::Double },
            Option { "requiredEventTypes"_s, JSON::Value::Type::Array }, Option { "desiredEventTypes"_s, JSON::Value::Type::Array },
        };
        for (auto& option : known) {
            JSValueRef value = propertyOf(context, object, option.name);
            if (!value || JSValueIsUndefined(context, value))
                continue;
            RefPtr json = fromJSValue(context, value);
            bool matches = json && (json->type() == option.type || (option.type == JSON::Value::Type::Double && json->type() == JSON::Value::Type::Integer));
            if (!matches) {
                exception = toErrorString(nullString(), option.name, option.type == JSON::Value::Type::Boolean ? "a boolean is expected"_s
                    : option.type == JSON::Value::Type::String ? "a string is expected"_s
                    : option.type == JSON::Value::Type::Array ? "an array of strings is expected"_s : "a number is expected"_s);
                return;
            }
            arguments->setValue(option.name, json.releaseNonNull());
        }
        JSValueRef function = propertyOf(context, object, "onEvent"_s);
        if (function && !JSValueIsUndefined(context, function)) {
            if (!isFunction(context, function)) {
                exception = toErrorString(nullString(), "onEvent"_s, "a function is expected"_s);
                return;
            }
            onEvent = toJSCallbackHandler(context, function, protect(runtime()));
        }
    }

    // Unique among this process's utterances; within JavaScript's safe integers.
    uint64_t identifier = 0;
    while (!identifier || m_utterances.contains(identifier))
        identifier = cryptographicallyRandomNumber<uint64_t>() & ((1ULL << 53) - 1);
    arguments->setDouble("utteranceId"_s, identifier);
    arguments->setBoolean("events"_s, !!onEvent);
    if (onEvent) {
        if (!m_utteranceEvents)
            m_utteranceEvents = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::TtsOnUtteranceEventHaiku);
        // The UI process sends the events to processes listening for them:
        // one listener while any utterance waits for its events.
        if (!m_utteranceListener) {
            m_utteranceEvents->addListener(frame, onEvent);
            m_utteranceListener = std::pair { frame, Ref { *onEvent } };
        }
        m_utterances.add(identifier, std::pair { frame, onEvent.releaseNonNull() });
    }
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), "tts.speak"_s, WTF::move(arguments),
        [protectedThis = Ref { *this }, identifier, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
            if (!result) {
                protectedThis->forget(identifier);
                callback->reportError(result.error());
                return;
            }
            callback->call();
        });
}

void WebExtensionAPITts::forget(uint64_t utterance)
{
    m_utterances.remove(utterance);
    if (!m_utterances.isEmpty() || !m_utteranceListener || !m_utteranceEvents)
        return;
    auto listener = *std::exchange(m_utteranceListener, std::nullopt);
    m_utteranceEvents->removeListener(listener.first, listener.second.ptr());
}

void WebExtensionAPITts::dispatchUtteranceEvent(uint64_t utterance, const JSON::Object& event, bool deliver)
{
    auto entry = m_utterances.find(utterance);
    if (entry == m_utterances.end())
        return;
    Ref handler = entry->value.second;
    auto type = event.getString("type"_s);
    bool last = type == "end"_s || type == "interrupted"_s || type == "cancelled"_s || type == "error"_s;
    if (last)
        forget(utterance);
    if (!deliver)
        return;
    auto context = handler->globalContext();
    Protected<JSValueRef> value(context, fromJSON(context, JSON::Value::parseJSON(event.toJSONString())));
    handler->call(value.get());
}

void WebExtensionAPITts::stop()
{
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), "tts.stop"_s, JSON::Object::create(), [](auto&&) { });
}

void WebExtensionAPITts::pause()
{
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), "tts.pause"_s, JSON::Object::create(), [](auto&&) { });
}

void WebExtensionAPITts::resume()
{
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), "tts.resume"_s, JSON::Object::create(), [](auto&&) { });
}

void WebExtensionAPITts::isSpeaking(Ref<WebExtensionCallbackHandler>&& callback)
{
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), "tts.isSpeaking"_s, JSON::Object::create(), WTF::move(callback));
}

void WebExtensionAPITts::getVoices(Ref<WebExtensionCallbackHandler>&& callback)
{
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), "tts.getVoices"_s, JSON::Object::create(), WTF::move(callback));
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
