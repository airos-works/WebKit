/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */

// The namespaces of Summit #393-#395 in the UI process: tts (the engine's
// speech synthesizer, one queue for every extension), declarativeContent
// (rules kept here, matched against tabs), topSites (the HISTORY browser
// command), readingList, power, system.*, fontSettings, browserSettings and
// contentSettings (the NAMESPACE browser command: the browser answers),
// pageCapture (the page's MHTML), dns (the system resolver) and
// captivePortal. Calls arrive in the SidebarActionHaiku message as
// "NAMESPACE.METHOD" with a JSON object; the answer is JSON.

#include "config.h"
#include "WebExtensionContext.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "APIContentWorld.h"
#include "APIData.h"
#include "BrowserCommandBrokerHaiku.h"
#include "ContentWorldShared.h"
#include "JavaScriptEvaluationResult.h"
#include "RunJavaScriptParameters.h"
#include "SummitHaikuTypes.h"
#include "WebExtensionAction.h"
#include "WebExtensionContextProxyMessages.h"
#include "WebExtensionController.h"
#include "WebExtensionNamespacesHaiku.h"
#include "WebExtensionNavigationURLFilter.h"
#include "WebExtensionScriptInjectionParameters.h"
#include "WebExtensionTab.h"
#include "WebExtensionUtilities.h"
#include "WebKitContext.h"
#include "WebPageProxy.h"
#include <WebCore/RunJavaScriptParameters.h>
#include <algorithm>
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <wtf/Deque.h>
#include <wtf/FileSystem.h>
#include <wtf/HashMap.h>
#include <wtf/JSONValues.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/WeakHashSet.h>
#include <wtf/WorkQueue.h>
#include <wtf/text/Base64.h>
#include <wtf/text/MakeString.h>

#if ENABLE(SPEECH_SYNTHESIS)
#include <WebCore/PlatformSpeechSynthesisUtterance.h>
#include <WebCore/PlatformSpeechSynthesisVoice.h>
#include <WebCore/PlatformSpeechSynthesizer.h>
#endif

namespace WebKit {

using NamespaceCompletion = CompletionHandler<void(std::expected<String, WebExtensionError>&&)>;

static String apiNameOf(const String& method)
{
    return makeString(method, "()"_s);
}

static RefPtr<JSON::Object> argumentsObject(const String& json)
{
    RefPtr value = JSON::Value::parseJSON(json);
    return value ? value->asObject() : nullptr;
}

// A BrowserSetting's answer: the browser's "controller" (the extension that
// controls it, "" for none) and "controllable" become this extension's
// levelOfControl.
static void resolveLevelOfControl(JSON::Object& object, const String& extension)
{
    if (!object.getValue("controller"_s) && !object.getValue("controllable"_s))
        return;
    auto controller = object.getString("controller"_s);
    bool controllable = object.getBoolean("controllable"_s).value_or(true);
    object.remove("controller"_s);
    object.remove("controllable"_s);
    if (!object.getString("levelOfControl"_s).isNull())
        return;
    object.setString("levelOfControl"_s, !controllable ? "not_controllable"_s
        : controller.isEmpty() ? "controllable_by_this_extension"_s
        : controller == extension ? "controlled_by_this_extension"_s : "controlled_by_other_extensions"_s);
}

static String resolveLevelsOfControl(const String& json, const String& extension)
{
    RefPtr value = JSON::Value::parseJSON(json);
    if (!value)
        return json;
    if (RefPtr object = value->asObject()) {
        resolveLevelOfControl(*object, extension);
        return object->toJSONString();
    }
    if (RefPtr array = value->asArray()) {
        for (Ref entry : *array) {
            if (RefPtr object = entry->asObject())
                resolveLevelOfControl(*object, extension);
        }
        return array->toJSONString();
    }
    return json;
}

// ---------------------------------------------------------------------------
// tts

#if ENABLE(SPEECH_SYNTHESIS)

class ExtensionSpeechQueueHaiku final : public WebCore::PlatformSpeechSynthesizerClient, public RefCounted<ExtensionSpeechQueueHaiku> {
public:
    static ExtensionSpeechQueueHaiku& singleton()
    {
        static NeverDestroyed<Ref<ExtensionSpeechQueueHaiku>> queue { adoptRef(*new ExtensionSpeechQueueHaiku) };
        return queue.get();
    }

    void ref() const final { RefCounted::ref(); }
    void deref() const final { RefCounted::deref(); }

    struct Utterance {
        RefPtr<WebExtensionContext> context;
        uint64_t identifier { 0 };
        bool events { false };
        HashSet<String> wanted;
        String text;
        String lang;
        String voiceName;
        std::optional<double> rate;
        std::optional<double> pitch;
        std::optional<double> volume;
        RefPtr<WebCore::PlatformSpeechSynthesisUtterance> platform;
    };

    WebCore::PlatformSpeechSynthesizer& synthesizer()
    {
        if (!m_synthesizer)
            m_synthesizer = WebCore::PlatformSpeechSynthesizer::create(*this);
        return *m_synthesizer;
    }

    void speak(Utterance&& utterance, bool enqueue)
    {
        m_contexts.add(*utterance.context);
        if (!enqueue) {
            for (auto& pending : std::exchange(m_pending, { }))
                send(pending, "cancelled"_s);
            if (m_current) {
                auto interrupted = *std::exchange(m_current, std::nullopt);
                m_paused = false;
                synthesizer().cancel();
                send(interrupted, "interrupted"_s);
            }
        }
        m_pending.append(WTF::move(utterance));
        startNext();
    }

    void stop()
    {
        for (auto& pending : std::exchange(m_pending, { }))
            send(pending, "cancelled"_s);
        if (m_current) {
            auto interrupted = *std::exchange(m_current, std::nullopt);
            m_paused = false;
            synthesizer().cancel();
            send(interrupted, "interrupted"_s);
        }
    }

    void pause()
    {
        if (m_current && !m_paused) {
            m_paused = true;
            synthesizer().pause();
        }
    }

    void resume()
    {
        if (m_current && m_paused) {
            m_paused = false;
            synthesizer().resume();
        }
    }

    bool isSpeaking() const { return !!m_current; }

    Ref<JSON::Array> voices(WebExtensionContext& context)
    {
        m_contexts.add(context);
        Ref list = JSON::Array::create();
        for (auto& voice : synthesizer().voiceList()) {
            Ref entry = JSON::Object::create();
            entry->setString("voiceName"_s, voice->name());
            if (!voice->lang().isEmpty())
                entry->setString("lang"_s, voice->lang());
            entry->setBoolean("remote"_s, !voice->localService());
            Ref types = JSON::Array::create();
            for (auto type : { "start"_s, "end"_s, "word"_s, "sentence"_s, "interrupted"_s, "cancelled"_s, "error"_s, "pause"_s, "resume"_s })
                types->pushString(type);
            entry->setArray("eventTypes"_s, WTF::move(types));
            list->pushObject(WTF::move(entry));
        }
        return list;
    }

    // An extension unloaded: its utterances go without events.
    void forget(WebExtensionContext& context)
    {
        m_contexts.remove(context);
        m_pending.removeAllMatching([&](auto& utterance) { return utterance.context == &context; });
        if (m_current && m_current->context == &context) {
            m_current = std::nullopt;
            m_paused = false;
            synthesizer().cancel();
            startNext();
        }
    }

private:
    ExtensionSpeechQueueHaiku() = default;

    void startNext()
    {
        if (m_current || m_pending.isEmpty())
            return;
        m_current = m_pending.takeFirst();
        auto& utterance = *m_current;
        Ref platform = WebCore::PlatformSpeechSynthesisUtterance::create(nullptr);
        platform->setText(utterance.text);
        if (!utterance.lang.isEmpty())
            platform->setLang(utterance.lang);
        if (utterance.rate)
            platform->setRate(static_cast<float>(*utterance.rate));
        if (utterance.pitch)
            platform->setPitch(static_cast<float>(*utterance.pitch));
        if (utterance.volume)
            platform->setVolume(static_cast<float>(*utterance.volume));
        RefPtr<WebCore::PlatformSpeechSynthesisVoice> chosen;
        for (auto& voice : synthesizer().voiceList()) {
            if (!utterance.voiceName.isEmpty() && voice->name() == utterance.voiceName) {
                chosen = voice.ptr();
                break;
            }
            if (!chosen && utterance.voiceName.isEmpty() && !utterance.lang.isEmpty() && voice->lang().startsWithIgnoringASCIICase(utterance.lang))
                chosen = voice.ptr();
        }
        if (chosen)
            platform->setVoice(chosen.get());
        utterance.platform = platform.copyRef();
        synthesizer().speak(WTF::move(platform));
    }

    Utterance* current(WebCore::PlatformSpeechSynthesisUtterance& platform)
    {
        return m_current && m_current->platform == &platform ? &*m_current : nullptr;
    }

    void send(const Utterance& utterance, ASCIILiteral type, std::optional<unsigned> charIndex = std::nullopt, std::optional<unsigned> length = std::nullopt, const String& errorMessage = { })
    {
        RefPtr context = utterance.context;
        if (!utterance.events || !context || !context->isLoaded())
            return;
        Ref event = JSON::Object::create();
        event->setString("type"_s, type);
        if (charIndex)
            event->setInteger("charIndex"_s, *charIndex);
        if (length)
            event->setInteger("length"_s, *length);
        if (!errorMessage.isEmpty())
            event->setString("errorMessage"_s, errorMessage);
        // The page drops its onEvent after the last event, wanted or not.
        bool deliver = utterance.wanted.isEmpty() || utterance.wanted.contains(String(type));
        bool last = type == "end"_s || type == "interrupted"_s || type == "cancelled"_s || type == "error"_s;
        if (!deliver && !last)
            return;
        Ref arguments = JSON::Array::create();
        arguments->pushDouble(static_cast<double>(utterance.identifier));
        arguments->pushObject(WTF::move(event));
        arguments->pushBoolean(deliver);
        constexpr auto listenerType = WebExtensionEventListenerType::TtsOnUtteranceEventHaiku;
        context->sendToProcessesForEvent(listenerType, Messages::WebExtensionContextProxy::DispatchHistoryEventHaiku(listenerType, arguments->toJSONString()));
    }

    void finished(WebCore::PlatformSpeechSynthesisUtterance& platform, ASCIILiteral type, const String& errorMessage = { })
    {
        auto* utterance = current(platform);
        if (!utterance)
            return;
        auto done = *std::exchange(m_current, std::nullopt);
        m_paused = false;
        send(done, type, type == "end"_s ? std::optional<unsigned> { done.text.length() } : std::nullopt, std::nullopt, errorMessage);
        startNext();
    }

    void didStartSpeaking(WebCore::PlatformSpeechSynthesisUtterance& platform) final
    {
        if (auto* utterance = current(platform))
            send(*utterance, "start"_s, 0u);
    }
    void didFinishSpeaking(WebCore::PlatformSpeechSynthesisUtterance& platform) final { finished(platform, "end"_s); }
    void didPauseSpeaking(WebCore::PlatformSpeechSynthesisUtterance& platform) final
    {
        if (auto* utterance = current(platform))
            send(*utterance, "pause"_s);
    }
    void didResumeSpeaking(WebCore::PlatformSpeechSynthesisUtterance& platform) final
    {
        if (auto* utterance = current(platform))
            send(*utterance, "resume"_s);
    }
    void speakingErrorOccurred(WebCore::PlatformSpeechSynthesisUtterance& platform) final
    {
        finished(platform, "error"_s, "The speech synthesizer could not speak the utterance."_s);
    }
    void boundaryEventOccurred(WebCore::PlatformSpeechSynthesisUtterance& platform, WebCore::SpeechBoundary boundary, unsigned charIndex, unsigned charLength) final
    {
        if (auto* utterance = current(platform))
            send(*utterance, boundary == WebCore::SpeechBoundary::SpeechWordBoundary ? "word"_s : "sentence"_s, charIndex, charLength);
    }
    void voicesDidChange() final
    {
        constexpr auto type = WebExtensionEventListenerType::TtsOnVoicesChangedHaiku;
        for (Ref context : m_contexts) {
            if (context->isLoaded())
                context->sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchHistoryEventHaiku(type, "[]"_s));
        }
    }

    RefPtr<WebCore::PlatformSpeechSynthesizer> m_synthesizer;
    std::optional<Utterance> m_current;
    Deque<Utterance> m_pending;
    bool m_paused { false };
    WeakHashSet<WebExtensionContext> m_contexts;
};

#endif // ENABLE(SPEECH_SYNTHESIS)

static void ttsHaiku(WebExtensionContext& context, const String& method, JSON::Object& arguments, NamespaceCompletion&& completion)
{
#if ENABLE(SPEECH_SYNTHESIS)
    auto& queue = ExtensionSpeechQueueHaiku::singleton();
    if (method == "tts.speak"_s) {
        ExtensionSpeechQueueHaiku::Utterance utterance;
        utterance.context = &context;
        utterance.identifier = static_cast<uint64_t>(arguments.getDouble("utteranceId"_s).value_or(0));
        utterance.events = arguments.getBoolean("events"_s).value_or(false);
        utterance.text = arguments.getString("utterance"_s);
        utterance.lang = arguments.getString("lang"_s);
        utterance.voiceName = arguments.getString("voiceName"_s);
        utterance.rate = arguments.getDouble("rate"_s);
        utterance.pitch = arguments.getDouble("pitch"_s);
        utterance.volume = arguments.getDouble("volume"_s);
        // Chrome's ranges (tts_extension_api.cc).
        if (utterance.rate && (*utterance.rate < 0.1 || *utterance.rate > 10)) {
            completion(toWebExtensionError("tts.speak()"_s, nullString(), "Invalid rate."_s));
            return;
        }
        if (utterance.pitch && (*utterance.pitch < 0 || *utterance.pitch > 2)) {
            completion(toWebExtensionError("tts.speak()"_s, nullString(), "Invalid pitch."_s));
            return;
        }
        if (utterance.volume && (*utterance.volume < 0 || *utterance.volume > 1)) {
            completion(toWebExtensionError("tts.speak()"_s, nullString(), "Invalid volume."_s));
            return;
        }
        auto gender = arguments.getString("gender"_s);
        if (!gender.isNull() && gender != "male"_s && gender != "female"_s) {
            completion(toWebExtensionError("tts.speak()"_s, nullString(), "Invalid gender."_s));
            return;
        }
        // desiredEventTypes filters the events onEvent gets (every voice
        // here has every event type, so requiredEventTypes changes nothing).
        if (RefPtr list = arguments.getArray("desiredEventTypes"_s)) {
            for (auto& entry : *list)
                utterance.wanted.add(entry->asString());
        }
        if (!utterance.voiceName.isEmpty()) {
            bool found = false;
            for (auto& voice : queue.synthesizer().voiceList())
                found |= voice->name() == utterance.voiceName;
            if (!found) {
                completion(toWebExtensionError("tts.speak()"_s, nullString(), "No voice is named that."_s));
                return;
            }
        }
        if (queue.synthesizer().voiceList().isEmpty()) {
            completion(toWebExtensionError("tts.speak()"_s, nullString(), "No speech synthesizer is installed (Summit speaks with eSpeak NG)."_s));
            return;
        }
        bool enqueue = arguments.getBoolean("enqueue"_s).value_or(false);
        queue.speak(WTF::move(utterance), enqueue);
        completion(String { "null"_s });
        return;
    }
    if (method == "tts.stop"_s)
        queue.stop();
    else if (method == "tts.pause"_s)
        queue.pause();
    else if (method == "tts.resume"_s)
        queue.resume();
    else if (method == "tts.isSpeaking"_s) {
        completion(String { queue.isSpeaking() ? "true"_s : "false"_s });
        return;
    } else if (method == "tts.getVoices"_s) {
        completion(queue.voices(context)->toJSONString());
        return;
    } else {
        completion(toWebExtensionError(apiNameOf(method), nullString(), "it is not implemented"_s));
        return;
    }
    completion(String { "null"_s });
#else
    UNUSED_PARAM(context);
    UNUSED_PARAM(arguments);
    if (method == "tts.getVoices"_s) {
        completion(String { "[]"_s });
        return;
    }
    if (method == "tts.isSpeaking"_s) {
        completion(String { "false"_s });
        return;
    }
    completion(toWebExtensionError(apiNameOf(method), nullString(), "this browser has no speech synthesis"_s));
#endif
}

// ---------------------------------------------------------------------------
// declarativeContent

struct DeclarativeContentRuleHaiku {
    String identifier;
    double priority { 100 };
    Ref<JSON::Object> json;
    struct Condition {
        std::optional<WebExtensionNavigationURLFilter> pageURL;
        Vector<String> css;
    };
    Vector<Condition> conditions;
    bool showAction { false };
    RefPtr<JSON::Object> icons;
    struct Script {
        Vector<String> js;
        Vector<String> css;
    };
    Vector<Script> scripts;
};

struct DeclarativeContentStateHaiku {
    bool loaded { false };
    Vector<DeclarativeContentRuleHaiku> rules;
    uint64_t nextIdentifier { 1 };
    // Per tab: what the rules changed, and for which page the scripts ran.
    struct Applied {
        bool showAction { false };
        bool icons { false };
        HashSet<String> scriptsRun;
        URL scriptsURL;
        uint64_t generation { 0 };
    };
    HashMap<WebExtensionTabIdentifier, Applied> applied;
};

static HashMap<const WebExtensionContext*, std::unique_ptr<DeclarativeContentStateHaiku>>& declarativeContentStates()
{
    static NeverDestroyed<HashMap<const WebExtensionContext*, std::unique_ptr<DeclarativeContentStateHaiku>>> states;
    return states;
}

static std::expected<DeclarativeContentRuleHaiku, String> parseDeclarativeContentRule(const JSON::Object& rule)
{
    DeclarativeContentRuleHaiku result { { }, 100, JSON::Object::create(), { }, false, nullptr, { } };
    result.identifier = rule.getString("id"_s);
    result.priority = rule.getDouble("priority"_s).value_or(100);
    RefPtr conditions = rule.getArray("conditions"_s);
    RefPtr actions = rule.getArray("actions"_s);
    if (!conditions || !actions)
        return makeUnexpected("a rule needs conditions and actions"_s);
    if (!conditions->length())
        return makeUnexpected("a rule needs at least one condition"_s);
    for (auto& value : *conditions) {
        RefPtr condition = value->asObject();
        if (!condition)
            return makeUnexpected("a condition must be an object"_s);
        DeclarativeContentRuleHaiku::Condition parsed;
        if (RefPtr pageURL = condition->getObject("pageUrl"_s)) {
            Ref wrapper = JSON::Object::create();
            Ref list = JSON::Array::create();
            list->pushObject(pageURL.releaseNonNull());
            wrapper->setArray("url"_s, WTF::move(list));
            auto filter = WebExtensionNavigationURLFilter::parse(wrapper.get());
            if (!filter)
                return makeUnexpected(makeString("pageUrl: "_s, filter.error()));
            parsed.pageURL = WTF::move(*filter);
        }
        if (RefPtr css = condition->getArray("css"_s)) {
            for (auto& selector : *css) {
                auto text = selector->asString();
                if (text.isNull())
                    return makeUnexpected("css must be an array of selectors"_s);
                parsed.css.append(text);
            }
        }
        result.conditions.append(WTF::move(parsed));
    }
    for (auto& value : *actions) {
        RefPtr action = value->asObject();
        auto type = action ? action->getString("instanceType"_s) : String();
        if (type == "declarativeContent.ShowAction"_s || type == "declarativeContent.ShowPageAction"_s)
            result.showAction = true;
        else if (type == "declarativeContent.SetIcon"_s)
            result.icons = action->getObject("imageData"_s);
        else if (type == "declarativeContent.RequestContentScript"_s) {
            DeclarativeContentRuleHaiku::Script script;
            for (bool javaScript : { true, false }) {
                if (RefPtr files = action->getArray(javaScript ? "js"_s : "css"_s)) {
                    for (auto& file : *files) {
                        auto path = file->asString();
                        if (path.isEmpty())
                            return makeUnexpected("RequestContentScript's js and css must be arrays of file paths"_s);
                        (javaScript ? script.js : script.css).append(path);
                    }
                }
            }
            result.scripts.append(WTF::move(script));
        } else
            return makeUnexpected(makeString("unknown action '"_s, type, "'"_s));
    }
    // The rule as getRules answers it.
    Ref json = JSON::Object::create();
    json->setString("id"_s, result.identifier);
    json->setDouble("priority"_s, result.priority);
    json->setArray("conditions"_s, conditions.releaseNonNull());
    json->setArray("actions"_s, actions.releaseNonNull());
    if (RefPtr tags = rule.getArray("tags"_s))
        json->setArray("tags"_s, tags.releaseNonNull());
    result.json = WTF::move(json);
    return result;
}

static String declarativeContentRulesPath(const WebExtensionContext& context)
{
    return context.storageIsPersistent() ? FileSystem::pathByAppendingComponent(context.storageDirectory(), "DeclarativeContentRules.json"_s) : String();
}

static DeclarativeContentStateHaiku& declarativeContentState(const WebExtensionContext& context)
{
    auto& state = *declarativeContentStates().ensure(&context, [] { return std::make_unique<DeclarativeContentStateHaiku>(); }).iterator->value;
    if (state.loaded)
        return state;
    state.loaded = true;
    // Chrome keeps declarative rules across browser restarts.
    auto path = declarativeContentRulesPath(context);
    std::optional<Vector<uint8_t>> contents;
    if (!path.isEmpty())
        contents = FileSystem::readEntireFile(path);
    RefPtr value = contents ? JSON::Value::parseJSON(String::fromUTF8(contents->span())) : nullptr;
    RefPtr saved = value ? value->asObject() : nullptr;
    RefPtr rules = saved ? saved->getArray("rules"_s) : nullptr;
    if (!rules)
        return state;
    state.nextIdentifier = static_cast<uint64_t>(saved->getDouble("nextIdentifier"_s).value_or(1));
    for (auto& entry : *rules) {
        RefPtr object = entry->asObject();
        if (!object)
            continue;
        if (auto rule = parseDeclarativeContentRule(*object))
            state.rules.append(WTF::move(*rule));
    }
    return state;
}

static void saveDeclarativeContentRules(const WebExtensionContext& context, const DeclarativeContentStateHaiku& state)
{
    auto path = declarativeContentRulesPath(context);
    if (path.isEmpty())
        return;
    Ref saved = JSON::Object::create();
    Ref rules = JSON::Array::create();
    for (auto& rule : state.rules)
        rules->pushObject(rule.json.copyRef());
    saved->setArray("rules"_s, WTF::move(rules));
    saved->setDouble("nextIdentifier"_s, static_cast<double>(state.nextIdentifier));
    auto text = makeUTF8CString(saved->toJSONString());
    FileSystem::overwriteEntireFile(path, byteCast<uint8_t>(text.span()));
}

void WebExtensionContext::declarativeContentHaiku(const String& method, const String& argumentsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    auto apiName = makeString("declarativeContent.onPageChanged."_s, method.substring(19), "()"_s);
    RefPtr arguments = argumentsObject(argumentsJSON);
    if (!arguments) {
        completion(toWebExtensionError(apiName, nullString(), "an object is expected"_s));
        return;
    }
    auto& state = declarativeContentState(*this);
    std::optional<HashSet<String>> identifiers;
    if (RefPtr list = arguments->getArray("ids"_s)) {
        identifiers = HashSet<String> { };
        for (auto& entry : *list)
            identifiers->add(entry->asString());
    }
    if (method == "declarativeContent.addRules"_s) {
        RefPtr list = arguments->getArray("rules"_s);
        if (!list) {
            completion(toWebExtensionError(apiName, "rules"_s, "an array is expected"_s));
            return;
        }
        Vector<DeclarativeContentRuleHaiku> added;
        HashSet<String> seen;
        for (auto& rule : state.rules)
            seen.add(rule.identifier);
        for (auto& entry : *list) {
            RefPtr object = entry->asObject();
            if (!object) {
                completion(toWebExtensionError(apiName, "rules"_s, "each rule must be an object"_s));
                return;
            }
            auto rule = parseDeclarativeContentRule(*object);
            if (!rule) {
                completion(toWebExtensionError(apiName, "rules"_s, rule.error()));
                return;
            }
            if (rule->identifier.isEmpty()) {
                // Chrome's generated identifiers.
                do
                    rule->identifier = makeString('_', state.nextIdentifier++, '_');
                while (seen.contains(rule->identifier));
                rule->json->setString("id"_s, rule->identifier);
            }
            if (!seen.add(rule->identifier).isNewEntry) {
                completion(toWebExtensionError(apiName, nullString(), makeString("Duplicate rule ID: "_s, rule->identifier)));
                return;
            }
            added.append(WTF::move(*rule));
        }
        Ref answer = JSON::Array::create();
        for (auto& rule : added) {
            answer->pushObject(rule.json.copyRef());
            state.rules.append(WTF::move(rule));
        }
        saveDeclarativeContentRules(*this, state);
        completion(answer->toJSONString());
        evaluateDeclarativeContentHaiku();
        return;
    }
    if (method == "declarativeContent.removeRules"_s) {
        state.rules.removeAllMatching([&](auto& rule) {
            return !identifiers || identifiers->contains(rule.identifier);
        });
        saveDeclarativeContentRules(*this, state);
        completion(String { "null"_s });
        evaluateDeclarativeContentHaiku();
        return;
    }
    if (method == "declarativeContent.getRules"_s) {
        Ref answer = JSON::Array::create();
        for (auto& rule : state.rules) {
            if (!identifiers || identifiers->contains(rule.identifier))
                answer->pushObject(rule.json.copyRef());
        }
        completion(answer->toJSONString());
        return;
    }
    completion(toWebExtensionError(apiName, nullString(), "it is not implemented"_s));
}

void WebExtensionContext::evaluateDeclarativeContentHaiku()
{
    for (Ref tab : openTabs())
        evaluateDeclarativeContentHaiku(tab);
}

// The rules' matches for a tab: its address, and for rules with css
// conditions, whether the page has the selectors (asked of the page in an
// isolated world, when it has loaded or its address changed; as in Chrome,
// no host permission is needed for that). Changes to the page's elements
// after that are not followed.
void WebExtensionContext::evaluateDeclarativeContentHaiku(WebExtensionTab& tab)
{
    if (!isLoaded())
        return;
    auto stateEntry = declarativeContentStates().find(this);
    if (stateEntry == declarativeContentStates().end() && !hasPermission("declarativeContent"_s))
        return;
    auto& state = declarativeContentState(*this);
    if (state.rules.isEmpty() && !state.applied.contains(tab.identifier()))
        return;
    auto& applied = state.applied.add(tab.identifier(), DeclarativeContentStateHaiku::Applied { }).iterator->value;
    auto generation = ++applied.generation;
    HashSet<String> selectorSet;
    for (auto& rule : state.rules) {
        for (auto& condition : rule.conditions) {
            for (auto& selector : condition.css)
                selectorSet.add(selector);
        }
    }
    Vector<String> selectors = copyToVector(selectorSet);
    auto apply = [this, protectedThis = Ref { *this }, tab = Ref { tab }, selectors, generation](const HashSet<String>& present) {
        if (!isLoaded())
            return;
        auto entry = declarativeContentStates().find(this);
        if (entry == declarativeContentStates().end())
            return;
        auto& state = *entry->value;
        auto appliedEntry = state.applied.find(tab->identifier());
        if (appliedEntry == state.applied.end() || appliedEntry->value.generation != generation)
            return;
        auto& applied = appliedEntry->value;
        if (!tab->isOpen()) {
            state.applied.remove(appliedEntry);
            return;
        }
        auto url = tab->url();
        bool showAction = false;
        RefPtr<JSON::Object> icons;
        double iconPriority = 0;
        Vector<const DeclarativeContentRuleHaiku*> scriptRules;
        for (auto& rule : state.rules) {
            bool matches = false;
            for (auto& condition : rule.conditions) {
                bool conditionMatches = !condition.pageURL || condition.pageURL->matches(url);
                for (auto& selector : condition.css)
                    conditionMatches = conditionMatches && present.contains(selector);
                if (conditionMatches) {
                    matches = true;
                    break;
                }
            }
            if (!matches)
                continue;
            showAction |= rule.showAction;
            if (rule.icons && (!icons || rule.priority > iconPriority)) {
                icons = rule.icons;
                iconPriority = rule.priority;
            }
            if (!rule.scripts.isEmpty())
                scriptRules.append(&rule);
        }
        // ShowAction enables the action for the tab; without a match the
        // tab follows the extension's own setting (action.disable()) again.
        if (showAction != applied.showAction) {
            applied.showAction = showAction;
            getOrCreateAction(tab.ptr())->setEnabled(showAction ? std::optional<bool> { true } : std::nullopt);
        }
        if (icons || applied.icons) {
            applied.icons = !!icons;
            getOrCreateAction(tab.ptr())->setIcons(icons);
        }
        // RequestContentScript: once per page, for the rules that match it.
        if (applied.scriptsURL != url) {
            applied.scriptsURL = url;
            applied.scriptsRun.clear();
        }
        for (auto* rule : scriptRules) {
            if (!applied.scriptsRun.add(rule->identifier).isNewEntry)
                continue;
            for (auto& script : rule->scripts) {
                if (!script.css.isEmpty()) {
                    WebExtensionScriptInjectionParameters parameters;
                    parameters.tabIdentifier = tab->identifier();
                    parameters.files = script.css;
                    scriptingInsertCSS(parameters, [](auto&&) { });
                }
                if (!script.js.isEmpty()) {
                    WebExtensionScriptInjectionParameters parameters;
                    parameters.tabIdentifier = tab->identifier();
                    parameters.files = script.js;
                    scriptingExecuteScriptNative(parameters, false, false, [](auto&&) { });
                }
            }
        }
    };
    RefPtr page = tab.nativePage();
    if (selectors.isEmpty() || !page || !tab.isLoadingComplete()) {
        apply({ });
        return;
    }
    // A JSON array of the selectors, and the answer: '1' or '0' for each.
    Ref list = JSON::Array::create();
    for (auto& selector : selectors)
        list->pushString(selector);
    auto source = IPC::TransferString::create(makeString("(() => "_s, list->toJSONString(), ".map(s => { try { return document.querySelector(s) ? '1' : '0'; } catch (e) { return '0'; } }).join(''))()"_s));
    if (!source) {
        apply({ });
        return;
    }
    RunJavaScriptParameters parameters { WTF::move(*source), JSC::SourceTaintedOrigin::Untainted, URL { },
        WebCore::RunAsAsyncFunction::No, std::nullopt, WebCore::ForceUserGesture::No, WebCore::RemoveTransientActivation::No };
    Ref world = API::ContentWorld::createNamelessWorld({ ContentWorldOption::DisableLegacyBuiltinOverrides });
    page->runJavaScriptInFrameInScriptWorld(WTF::move(parameters), std::nullopt, world, true, [selectors, apply = WTF::move(apply)](auto&& result) mutable {
        String answer;
        if (result) {
            auto root = result->map().find(result->root());
            if (root != result->map().end()) {
                if (auto* string = std::get_if<String>(&root->value))
                    answer = *string;
            }
        }
        HashSet<String> present;
        for (size_t i = 0; i < selectors.size() && i < answer.length(); ++i) {
            if (answer[i] == '1')
                present.add(selectors[i]);
        }
        apply(present);
    });
}

void WebExtensionContext::extensionNamespacesTabChangedHaiku(WebExtensionTab& tab, OptionSet<WebExtensionTab::ChangedProperties> properties)
{
    if (!properties.containsAny({ WebExtensionTab::ChangedProperties::URL, WebExtensionTab::ChangedProperties::Loading }))
        return;
    if (!hasPermission("declarativeContent"_s))
        return;
    evaluateDeclarativeContentHaiku(tab);
}

// ---------------------------------------------------------------------------
// pageCapture

static void pageCaptureHaiku(WebExtensionContext& context, JSON::Object& arguments, NamespaceCompletion&& completion)
{
    static constexpr auto apiName = "pageCapture.saveAsMHTML()"_s;
#if ENABLE(MHTML)
    auto number = arguments.getDouble("tabId"_s);
    auto identifier = number ? toWebExtensionTabIdentifier(*number) : std::nullopt;
    RefPtr tab = identifier ? context.getTab(*identifier) : nullptr;
    RefPtr page = tab ? tab->nativePage() : nullptr;
    if (!tab || !page || !tab->isOpen()) {
        completion(toWebExtensionError(apiName, "tabId"_s, "tab not found"_s));
        return;
    }
    if (!tab->extensionHasPermission() && !context.hasPermission(tab->url(), tab.get())) {
        completion(toWebExtensionError(apiName, nullString(), "this extension does not have access to this tab"_s));
        return;
    }
    page->getContentsAsMHTMLData([completion = WTF::move(completion)](API::Data* data) mutable {
        if (!data || !data->size()) {
            completion(toWebExtensionError(apiName, nullString(), "the page could not be saved"_s));
            return;
        }
        Ref answer = JSON::Object::create();
        answer->setString("data"_s, base64EncodeToString(data->span()));
        answer->setString("type"_s, "multipart/related"_s);
        completion(answer->toJSONString());
    });
#else
    UNUSED_PARAM(context);
    UNUSED_PARAM(arguments);
    completion(toWebExtensionError(apiName, nullString(), "this browser cannot save pages as MHTML"_s));
#endif
}

// ---------------------------------------------------------------------------
// dns

static void dnsResolveHaiku(JSON::Object& arguments, NamespaceCompletion&& completion)
{
    auto hostname = arguments.getString("hostname"_s);
    HashSet<String> flags;
    if (RefPtr list = arguments.getArray("flags"_s)) {
        for (auto& entry : *list)
            flags.add(entry->asString());
    }
    if (hostname.isEmpty() || hostname.length() > 253) {
        completion(toWebExtensionError("dns.resolve()"_s, nullString(), "NS_ERROR_UNKNOWN_HOST"_s));
        return;
    }
    if (flags.contains("offline"_s)) {
        // Firefox answers offline lookups from its cache only; this one is
        // the system's.
        completion(toWebExtensionError("dns.resolve()"_s, nullString(), "NS_ERROR_OFFLINE"_s));
        return;
    }
    static NeverDestroyed<Ref<WorkQueue>> queue { WorkQueue::create("Summit dns.resolve"_s) };
    queue.get()->dispatch([hostname = hostname.isolatedCopy(), flags = crossThreadCopy(flags), completion = WTF::move(completion)]() mutable {
        addrinfo hints { };
        hints.ai_family = flags.contains("disable_ipv4"_s) ? AF_INET6 : flags.contains("disable_ipv6"_s) ? AF_INET : AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_flags = flags.contains("canonical_name"_s) ? AI_CANONNAME : 0;
        addrinfo* result = nullptr;
        auto name = makeUTF8CString(hostname);
        int error = getaddrinfo(name.legacyCStringPointer(), nullptr, &hints, &result);
        Vector<String> addresses;
        String canonicalName;
        if (!error && result) {
            if (result->ai_canonname)
                canonicalName = String::fromLatin1(result->ai_canonname);
            for (auto* entry = result; entry; entry = entry->ai_next) {
                char text[INET6_ADDRSTRLEN] = { };
                const void* address = nullptr;
                if (entry->ai_family == AF_INET)
                    address = &reinterpret_cast<sockaddr_in*>(entry->ai_addr)->sin_addr;
                else if (entry->ai_family == AF_INET6)
                    address = &reinterpret_cast<sockaddr_in6*>(entry->ai_addr)->sin6_addr;
                if (address && inet_ntop(entry->ai_family, address, text, sizeof(text))) {
                    auto string = String::fromLatin1(text);
                    if (!addresses.contains(string))
                        addresses.append(string);
                }
            }
            freeaddrinfo(result);
        }
        RunLoop::mainSingleton().dispatch([addresses = crossThreadCopy(addresses), canonicalName = canonicalName.isolatedCopy(), completion = WTF::move(completion)]() mutable {
            if (addresses.isEmpty()) {
                completion(toWebExtensionError("dns.resolve()"_s, nullString(), "NS_ERROR_UNKNOWN_HOST"_s));
                return;
            }
            Ref answer = JSON::Object::create();
            Ref list = JSON::Array::create();
            for (auto& address : addresses)
                list->pushString(address);
            answer->setArray("addresses"_s, WTF::move(list));
            if (!canonicalName.isEmpty())
                answer->setString("canonicalName"_s, canonicalName);
            // The system's resolver, not DNS over HTTPS.
            answer->setBoolean("isTRR"_s, false);
            completion(answer->toJSONString());
        });
    });
}

// ---------------------------------------------------------------------------
// The browser's answers (NAMESPACE browser command)

void WebExtensionContext::browserNamespaceQueryHaiku(const String& namespaceName, const String& method, const String& argumentsJSON, std::optional<WebExtensionTabIdentifier> tabIdentifier, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    auto apiName = makeString(namespaceName, '.', method, "()"_s);
    NativeBrowserCommand message(B_WEBKIT_BROWSER_COMMAND);
    if (message.AddUInt32("command", B_WEBKIT_BROWSER_NAMESPACE) != B_OK
        || message.AddString("namespace", makeUTF8CString(namespaceName).legacyCStringPointer()) != B_OK
        || message.AddString("method", makeUTF8CString(method).legacyCStringPointer()) != B_OK
        || message.AddString("arguments", makeUTF8CString(argumentsJSON).legacyCStringPointer()) != B_OK
        || message.AddString("extension", makeUTF8CString(uniqueIdentifier()).legacyCStringPointer()) != B_OK
        || message.AddString("extension_name", makeUTF8CString(protect(extension())->displayName()).legacyCStringPointer()) != B_OK) {
        completion(toWebExtensionError(apiName, nullString(), "out of memory"_s));
        return;
    }
    if (tabIdentifier) {
        RefPtr tab = getTab(*tabIdentifier);
        if (!tab || !tab->isOpen() || !tab->extensionHasAccess()) {
            completion(toWebExtensionError(apiName, "tabId"_s, "tab not found"_s));
            return;
        }
        if (!addNativeBrowserCommandTab(message, *tab)) {
            completion(toWebExtensionError(apiName, "tabId"_s, "the tab is not available in the browser"_s));
            return;
        }
    }
    // BrowserSetting answers carry the controlling extension; each extension
    // sees its levelOfControl.
    sendNativeBrowserQueryHaiku(WTF::move(message), apiName, [extension = uniqueIdentifier(), completion = WTF::move(completion)](std::expected<String, WebExtensionError>&& result) mutable {
        if (!result) {
            completion(WTF::move(result));
            return;
        }
        completion(resolveLevelsOfControl(*result, extension));
    });
}

// browserSettings: what Firefox offers, each answered by the browser (it
// knows which it has a preference for); captivePortal.canonicalURL here.
static void browserSettingsHaiku(WebExtensionContext& context, const String& method, JSON::Object& arguments, NamespaceCompletion&& completion)
{
    auto setting = arguments.getString("setting"_s);
    auto operation = method.substring(16);
    if (setting == "captivePortal.canonicalURL"_s) {
        if (!context.hasPermission("captivePortal"_s)) {
            completion(toWebExtensionError(apiNameOf(method), nullString(), "permission denied"_s));
            return;
        }
        if (operation != "get"_s) {
            completion(toWebExtensionError(makeString("captivePortal.canonicalURL."_s, operation, "()"_s), nullString(), "this setting cannot be changed"_s));
            return;
        }
        // Firefox's default; this browser does not probe for portals.
        completion(String { "{\"value\":\"http://detectportal.firefox.com/canonical.html\",\"levelOfControl\":\"not_controllable\"}"_s });
        return;
    }
    if (!context.hasPermission("browserSettings"_s) || !setting.startsWith("browserSettings."_s)) {
        completion(toWebExtensionError(apiNameOf(method), nullString(), "permission denied"_s));
        return;
    }
    Ref forwarded = JSON::Object::create();
    forwarded->setString("setting"_s, setting.substring(16));
    if (RefPtr details = arguments.getObject("details"_s))
        forwarded->setObject("details"_s, details.releaseNonNull());
    context.browserNamespaceQueryHaiku("browserSettings"_s, operation, forwarded->toJSONString(), std::nullopt, WTF::move(completion));
}

// ---------------------------------------------------------------------------

bool WebExtensionContext::isExtensionNamespaceMethodHaiku(const String& method)
{
    static constexpr std::array prefixes { "tts."_s, "declarativeContent."_s, "topSites."_s, "readingList."_s, "power."_s,
        "system."_s, "fontSettings."_s, "pageCapture."_s, "dns."_s, "browserSettings."_s, "captivePortal."_s, "contentSettings."_s };
    for (auto prefix : prefixes) {
        if (method.startsWith(prefix))
            return true;
    }
    return false;
}

void WebExtensionContext::extensionNamespaceHaiku(const String& method, const String& argumentsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    auto namespaceName = method.left(method.find('.'));
    auto member = method.substring(namespaceName.length() + 1);
    RefPtr arguments = argumentsObject(argumentsJSON);
    if (!arguments) {
        completion(toWebExtensionError(apiNameOf(method), nullString(), "an object is expected"_s));
        return;
    }
    // system.cpu.getInfo needs system.cpu; the others their namespace's name
    // (browserSettings' BrowserSetting objects check theirs).
    auto permission = namespaceName == "system"_s ? makeString("system."_s, member.left(member.find('.'))) : namespaceName;
    if (namespaceName != "browserSettings"_s && !hasPermission(permission)) {
        completion(toWebExtensionError(apiNameOf(method), nullString(), makeString("the extension has no "_s, permission, " permission"_s)));
        return;
    }
    if (namespaceName == "tts"_s) {
        ttsHaiku(*this, method, *arguments, WTF::move(completion));
        return;
    }
    if (namespaceName == "declarativeContent"_s) {
        declarativeContentHaiku(method, argumentsJSON, WTF::move(completion));
        return;
    }
    if (namespaceName == "pageCapture"_s) {
        pageCaptureHaiku(*this, *arguments, WTF::move(completion));
        return;
    }
    if (namespaceName == "dns"_s) {
        dnsResolveHaiku(*arguments, WTF::move(completion));
        return;
    }
    if (namespaceName == "browserSettings"_s) {
        browserSettingsHaiku(*this, method, *arguments, WTF::move(completion));
        return;
    }
    if (namespaceName == "captivePortal"_s) {
        // This browser does not probe for captive portals.
        completion(String { member == "getState"_s ? "\"unknown\""_s : "-1"_s });
        return;
    }
    if (namespaceName == "topSites"_s) {
        // The history's most visited pages, as the HISTORY command answers them.
        NativeBrowserCommand message(B_WEBKIT_BROWSER_COMMAND);
        if (message.AddUInt32("command", B_WEBKIT_BROWSER_HISTORY) != B_OK
            || message.AddString("method", "topSites") != B_OK
            || message.AddString("arguments", makeUTF8CString(argumentsJSON).legacyCStringPointer()) != B_OK) {
            completion(toWebExtensionError(apiNameOf(method), nullString(), "out of memory"_s));
            return;
        }
        sendNativeBrowserQueryHaiku(WTF::move(message), apiNameOf(method), WTF::move(completion));
        return;
    }
    // readingList, power, system, fontSettings, contentSettings: the browser's.
    browserNamespaceQueryHaiku(namespaceName, member, argumentsJSON, std::nullopt, WTF::move(completion));
}

void WebExtensionContext::unloadExtensionNamespacesHaiku()
{
#if ENABLE(SPEECH_SYNTHESIS)
    ExtensionSpeechQueueHaiku::singleton().forget(*this);
#endif
    declarativeContentStates().remove(this);
    // chrome.power: the browser stops keeping the screen on for it.
    if (hasPermission("power"_s))
        browserNamespaceQueryHaiku("power"_s, "releaseKeepAwake"_s, "{}"_s, std::nullopt, [](auto&&) { });
}

// ---------------------------------------------------------------------------
// Events the browser reports

bool dispatchExtensionNamespaceEventHaiku(WebExtensionController& controller, const String& event, const String& argumentsJSON)
{
    struct Entry {
        ASCIILiteral name;
        WebExtensionEventListenerType type;
        ASCIILiteral permission;
    };
    static constexpr std::array entries {
        Entry { "readingList.onEntryAdded"_s, WebExtensionEventListenerType::ReadingListOnEntryAddedHaiku, "readingList"_s },
        Entry { "readingList.onEntryRemoved"_s, WebExtensionEventListenerType::ReadingListOnEntryRemovedHaiku, "readingList"_s },
        Entry { "readingList.onEntryUpdated"_s, WebExtensionEventListenerType::ReadingListOnEntryUpdatedHaiku, "readingList"_s },
        Entry { "fontSettings.onFontChanged"_s, WebExtensionEventListenerType::FontSettingsOnFontChangedHaiku, "fontSettings"_s },
        Entry { "fontSettings.onDefaultFontSizeChanged"_s, WebExtensionEventListenerType::FontSettingsOnDefaultFontSizeChangedHaiku, "fontSettings"_s },
        Entry { "fontSettings.onDefaultFixedFontSizeChanged"_s, WebExtensionEventListenerType::FontSettingsOnDefaultFixedFontSizeChangedHaiku, "fontSettings"_s },
        Entry { "fontSettings.onMinimumFontSizeChanged"_s, WebExtensionEventListenerType::FontSettingsOnMinimumFontSizeChangedHaiku, "fontSettings"_s },
        Entry { "system.display.onDisplayChanged"_s, WebExtensionEventListenerType::SystemDisplayOnDisplayChangedHaiku, "system.display"_s },
        Entry { "system.storage.onAttached"_s, WebExtensionEventListenerType::SystemStorageOnAttachedHaiku, "system.storage"_s },
        Entry { "system.storage.onDetached"_s, WebExtensionEventListenerType::SystemStorageOnDetachedHaiku, "system.storage"_s },
        Entry { "browserSettings.onChange"_s, WebExtensionEventListenerType::BrowserSettingOnChangeHaiku, "browserSettings"_s },
        Entry { "tabCapture.onStatusChanged"_s, WebExtensionEventListenerType::TabCaptureOnStatusChangedHaiku, "tabCapture"_s },
    };
    auto entry = std::ranges::find_if(entries, [&](auto& candidate) { return event == candidate.name; });
    if (entry == entries.end())
        return false;
    RefPtr value = JSON::Value::parseJSON(argumentsJSON);
    if (!value || !value->asArray())
        return false;
    auto type = entry->type;
    String permission = entry->permission;
    for (Ref context : controller.extensionContexts()) {
        if (!context->isLoaded() || !context->hasPermission(permission))
            continue;
        String json = argumentsJSON;
        if (type == WebExtensionEventListenerType::BrowserSettingOnChangeHaiku || type == WebExtensionEventListenerType::FontSettingsOnFontChangedHaiku
            || type == WebExtensionEventListenerType::FontSettingsOnDefaultFontSizeChangedHaiku || type == WebExtensionEventListenerType::FontSettingsOnDefaultFixedFontSizeChangedHaiku
            || type == WebExtensionEventListenerType::FontSettingsOnMinimumFontSizeChangedHaiku) {
            // browserSettings.onChange's arguments are [full setting name, details].
            RefPtr copy = JSON::Value::parseJSON(argumentsJSON);
            if (RefPtr array = copy->asArray()) {
                for (Ref argument : *array) {
                    if (RefPtr object = argument->asObject())
                        resolveLevelOfControl(*object, context->uniqueIdentifier());
                }
                if (type == WebExtensionEventListenerType::BrowserSettingOnChangeHaiku && array->length() == 2) {
                    // The listeners' argument is the details: the setting's
                    // full name picks the BrowserSetting object.
                    auto name = array->get(0)->asString();
                    Ref named = JSON::Array::create();
                    named->pushString(name.startsWith("browserSettings."_s) || name.startsWith("captivePortal."_s) ? name : makeString("browserSettings."_s, name));
                    named->pushValue(array->get(1));
                    array = WTF::move(named);
                }
                json = array->toJSONString();
            }
        }
        context->wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [context, type, json] {
            context->sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchHistoryEventHaiku(type, json));
        });
    }
    return true;
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
