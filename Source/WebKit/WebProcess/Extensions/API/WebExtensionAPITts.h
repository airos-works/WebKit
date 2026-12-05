/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionAPITts.h"
#include "WebExtensionAPIEvent.h"
#include "WebExtensionAPIObject.h"
#include <wtf/HashMap.h>
#include <wtf/JSONValues.h>

namespace WebKit {

// chrome.tts: the UI process speaks (one queue for every extension, as in
// Chrome) with the engine's speech synthesizer. A speak() call with onEvent
// keeps the function here until its last event (end, interrupted, cancelled
// or error); the events arrive as TtsOnUtteranceEventHaiku, for which this
// object listens while it has such calls.
class WebExtensionAPITts : public WebExtensionAPIObject, public JSWebExtensionWrappable {
    WEB_EXTENSION_DECLARE_JS_WRAPPER_CLASS(WebExtensionAPITts, tts, tts);

public:
    void speak(WebCore::FrameIdentifier, JSContextRef, const String& utterance, JSValueRef options, Ref<WebExtensionCallbackHandler>&&, String& outExceptionString);
    void stop();
    void pause();
    void resume();
    void isSpeaking(Ref<WebExtensionCallbackHandler>&&);
    void getVoices(Ref<WebExtensionCallbackHandler>&&);

    RefPtr<JSON::Object> eventTypes();
    RefPtr<JSON::Object> voiceGenders();

    WebExtensionAPIEvent& onVoicesChanged();

    // deliver: false for a last event the extension did not ask for (it only ends the utterance).
    void dispatchUtteranceEvent(uint64_t utterance, const JSON::Object& event, bool deliver);

private:
    void forget(uint64_t utterance);

    RefPtr<WebExtensionAPIEvent> m_onVoicesChanged;
    // Listens for TtsOnUtteranceEventHaiku while utterances wait for events.
    RefPtr<WebExtensionAPIEvent> m_utteranceEvents;
    HashMap<uint64_t, std::pair<WebCore::FrameIdentifier, Ref<WebExtensionCallbackHandler>>> m_utterances;
    std::optional<std::pair<WebCore::FrameIdentifier, Ref<WebExtensionCallbackHandler>>> m_utteranceListener;
};

} // namespace WebKit

SPECIALIZE_TYPE_TRAITS_WEB_EXTENSION(WebExtensionAPITts, tts);

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
