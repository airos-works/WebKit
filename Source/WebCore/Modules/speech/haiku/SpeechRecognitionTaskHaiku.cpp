/*
 * Copyright (C) 2026 Summit contributors.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHORS ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 */

// SpeechRecognition on Haiku (Summit #159): see SpeechRecognitionTaskHaiku.h.
//
// Environment, for testing (docs/speech-recognition.md in Summit):
//   SUMMIT_RECOGNITION_SHIM=<file>      another libsummitspeech.so
//   SUMMIT_RECOGNITION_MODEL=<name>     a model's name or directory, instead
//                                       of one chosen by language
//   SUMMIT_RECOGNITION_DEVICE=any       let the Neural Kit pick the device
//                                       (default: the CPU)
//   SUMMIT_RECOGNITION_SILENCE_MS=<n>   the pause that ends an utterance
//                                       (default 1000; 1600 when continuous)
//   SUMMIT_RECOGNITION_INTERIM_MS=<n>   how often results that are not final
//                                       are made (default 1500)
//   SUMMIT_RECOGNITION_VAD=0            everything captured goes to the
//                                       model, and only stop() ends an
//                                       utterance
//   SUMMIT_RECOGNITION_TRACE=1          logs to stderr

#include "config.h"
#include "SpeechRecognitionTaskHaiku.h"

#if PLATFORM(HAIKU) && ENABLE(MEDIA_STREAM)

#include "SpeechRecognitionShimHaiku.h"
#include "SpeechRecognitionUpdate.h"
#include <OS.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <image.h>
#include <wtf/FileSystem.h>
#include <wtf/MainThread.h>
#include <wtf/text/CString.h>
#include <wtf/text/MakeString.h>

namespace WebCore {

namespace {

bool traceEnabled()
{
    static bool enabled = [] {
        const char* value = getenv("SUMMIT_RECOGNITION_TRACE");
        return value && *value && strcmp(value, "0");
    }();
    return enabled;
}

#define SPEECH_TRACE(...) do { \
        if (traceEnabled()) { \
            fprintf(stderr, "Summit speech recognition: " __VA_ARGS__); \
            fputc('\n', stderr); \
        } \
    } while (0)

long environmentNumber(const char* name, long fallback, long minimum, long maximum)
{
    const char* value = getenv(name);
    if (!value || !*value)
        return fallback;
    char* end = nullptr;
    long number = strtol(value, &end, 10);
    if (end == value)
        return fallback;
    return std::clamp(number, minimum, maximum);
}

// The functions of libsummitspeech.so.
struct ShimLibrary {
    decltype(&summit_speech_create) create { nullptr };
    decltype(&summit_speech_feed) feed { nullptr };
    decltype(&summit_speech_end_utterance) endUtterance { nullptr };
    decltype(&summit_speech_cancel) cancel { nullptr };
    decltype(&summit_speech_destroy) destroy { nullptr };
};

// The directory of the library this code is in (libWebKit.so): the engine
// keeps libsummitspeech.so beside it.
String engineLibraryDirectory()
{
    int32 cookie = 0;
    image_info image;
    auto self = reinterpret_cast<addr_t>(&engineLibraryDirectory);
    while (get_next_image_info(B_CURRENT_TEAM, &cookie, &image) == B_OK) {
        auto text = reinterpret_cast<addr_t>(image.text);
        if (self >= text && self - text < static_cast<addr_t>(image.text_size))
            return FileSystem::parentPath(String::fromUTF8(image.name));
    }
    return { };
}

const ShimLibrary* loadShimLibrary()
{
    Vector<String> candidates;
    if (const char* file = getenv("SUMMIT_RECOGNITION_SHIM"); file && *file)
        candidates.append(String::fromUTF8(file));
    if (auto directory = engineLibraryDirectory(); !directory.isEmpty())
        candidates.append(FileSystem::pathByAppendingComponent(directory, "libsummitspeech.so"_s));
    // The library search path last (an installation that keeps it elsewhere).
    candidates.append("libsummitspeech.so"_s);

    for (auto& candidate : candidates) {
        // Everything resolved now: where libneural.so is missing, or has no
        // speech recogniser yet, this fails here and not at the first call.
        void* handle = dlopen(makeUTF8CString(candidate).legacyCStringPointer(), RTLD_NOW | RTLD_LOCAL);
        if (!handle) {
            SPEECH_TRACE("%s does not load: %s", makeUTF8CString(candidate).legacyCStringPointer(), dlerror());
            continue;
        }
        auto version = reinterpret_cast<decltype(&summit_speech_api_version)>(dlsym(handle, "summit_speech_api_version"));
        static ShimLibrary library;
        library.create = reinterpret_cast<decltype(library.create)>(dlsym(handle, "summit_speech_create"));
        library.feed = reinterpret_cast<decltype(library.feed)>(dlsym(handle, "summit_speech_feed"));
        library.endUtterance = reinterpret_cast<decltype(library.endUtterance)>(dlsym(handle, "summit_speech_end_utterance"));
        library.cancel = reinterpret_cast<decltype(library.cancel)>(dlsym(handle, "summit_speech_cancel"));
        library.destroy = reinterpret_cast<decltype(library.destroy)>(dlsym(handle, "summit_speech_destroy"));
        if (!version || version() != SUMMIT_SPEECH_API_VERSION || !library.create || !library.feed
            || !library.endUtterance || !library.cancel || !library.destroy) {
            fprintf(stderr, "Summit speech recognition: %s is not the library this engine was built with (interface %d wanted)\n", makeUTF8CString(candidate).legacyCStringPointer(), SUMMIT_SPEECH_API_VERSION);
            dlclose(handle);
            continue;
        }
        SPEECH_TRACE("using %s", makeUTF8CString(candidate).legacyCStringPointer());
        // Never closed: its threads may run until the process ends.
        return &library;
    }
    return nullptr;
}

const ShimLibrary* shimLibrary()
{
    static const ShimLibrary* library = loadShimLibrary();
    return library;
}

// What a model writes for sound that is not speech: "[BLANK_AUDIO]",
// "(music)". Not something that was said.
bool isNonSpeechAnnotation(const String& text)
{
    if (text.length() < 2)
        return false;
    auto first = text[0];
    auto last = text[text.length() - 1];
    return (first == '[' && last == ']' && text.find(']') == text.length() - 1)
        || (first == '(' && last == ')' && text.find(')') == text.length() - 1);
}

// Audio from before speech was noticed that goes to the model with it.
constexpr double preRollSeconds = 0.4;

} // namespace

// What the library's callback gets: a way to the task that stays valid
// while the task goes away.
struct SpeechRecognitionTaskHaiku::CallbackTarget {
    WTF_DEPRECATED_MAKE_STRUCT_FAST_ALLOCATED(CallbackTarget);
    ThreadSafeWeakPtr<SpeechRecognitionTaskHaiku> task;
};

bool SpeechRecognitionTaskHaiku::isAvailable()
{
    return !!shimLibrary();
}

RefPtr<SpeechRecognitionTaskHaiku> SpeechRecognitionTaskHaiku::create(SpeechRecognitionConnectionClientIdentifier identifier, const String& language, bool continuous, bool interimResults, DelegateCallback&& delegateCallback, Function<void()>&& audioNoLongerNeeded, std::optional<SpeechRecognitionError>& error)
{
    ASSERT(isMainThread());
    auto* library = shimLibrary();
    if (!library) {
        fprintf(stderr, "Summit speech recognition: not available: libsummitspeech.so or the system's libneural.so (with BSpeechRecognizer) is missing\n");
        error = SpeechRecognitionError { SpeechRecognitionErrorType::ServiceNotAllowed, "Speech recognition is not available on this system"_s };
        return nullptr;
    }

    Ref task = adoptRef(*new SpeechRecognitionTaskHaiku(identifier, continuous, interimResults, WTF::move(delegateCallback), WTF::move(audioNoLongerNeeded)));
    task->m_callbackTarget = new CallbackTarget { ThreadSafeWeakPtr { task.get() } };

    auto languageTag = makeUTF8CString(language);
    summit_speech_config config;
    memset(&config, 0, sizeof(config));
    config.size = sizeof(config);
    config.language = languageTag.legacyCStringPointer();
    config.model = getenv("SUMMIT_RECOGNITION_MODEL");
    if (const char* device = getenv("SUMMIT_RECOGNITION_DEVICE"); device && !strcmp(device, "any"))
        config.flags |= SUMMIT_SPEECH_ANY_DEVICE;
    if (interimResults)
        config.interim_interval = environmentNumber("SUMMIT_RECOGNITION_INTERIM_MS", 1500, 300, 60000) * 1000;

    int code = SUMMIT_SPEECH_OK;
    char message[512] = "";
    task->m_session = library->create(&config, &shimCallback, task->m_callbackTarget, &code, message, sizeof(message));
    if (!task->m_session) {
        delete std::exchange(task->m_callbackTarget, nullptr);
        auto type = code == SUMMIT_SPEECH_NO_LANGUAGE ? SpeechRecognitionErrorType::LanguageNotSupported : SpeechRecognitionErrorType::ServiceNotAllowed;
        error = SpeechRecognitionError { type, makeString("Speech recognition: "_s, String::fromUTF8(message)) };
        return nullptr;
    }
    SPEECH_TRACE("started: language \"%s\", %s, %s", languageTag.legacyCStringPointer(), continuous ? "continuous" : "one utterance", interimResults ? "with interim results" : "final results only");
    return task;
}

SpeechRecognitionTaskHaiku::SpeechRecognitionTaskHaiku(SpeechRecognitionConnectionClientIdentifier identifier, bool continuous, bool interimResults, DelegateCallback&& delegateCallback, Function<void()>&& audioNoLongerNeeded)
    : m_identifier(identifier)
    , m_continuous(continuous)
    , m_interimResults(interimResults)
    , m_delegateCallback(WTF::move(delegateCallback))
    , m_audioNoLongerNeeded(WTF::move(audioNoLongerNeeded))
{
    // A recognition of one utterance answers soon after the person stops.
    // A continuous one waits longer before it takes a pause for the end of
    // a sentence: the model does better on whole sentences than on halves
    // (measured with a speaker who pauses for a second between phrases).
    SpeechEndpointerSettings settings;
    settings.trailingSilence = environmentNumber("SUMMIT_RECOGNITION_SILENCE_MS", continuous ? 1600 : 1000, 200, 10000) / 1000.;
    m_endpointer = SpeechEndpointer(settings);
    if (const char* value = getenv("SUMMIT_RECOGNITION_VAD"); value && !strcmp(value, "0"))
        m_useEndpointer = false;
}

SpeechRecognitionTaskHaiku::~SpeechRecognitionTaskHaiku()
{
    closeSession();
}

void SpeechRecognitionTaskHaiku::closeSession()
{
    if (!m_session)
        return;
    // After this the callback does not run any more, so nothing uses the
    // target either.
    shimLibrary()->destroy(std::exchange(m_session, nullptr));
    delete std::exchange(m_callbackTarget, nullptr);
}

void SpeechRecognitionTaskHaiku::invalidate()
{
    ASSERT(isMainThread());
    closeSession();
    m_state = State::Done;
}

// On a thread of the library's.
void SpeechRecognitionTaskHaiku::shimCallback(void* cookie, const summit_speech_event* event)
{
    RefPtr task = static_cast<CallbackTarget*>(cookie)->task.get();
    if (!task)
        return;
    callOnMainThread([task = WTF::move(task), type = event->type, error = event->error, status = event->status, utterance = event->utterance, isFinal = !!event->final,
        text = String::fromUTF8(event->text ? event->text : "").isolatedCopy(), language = String::fromUTF8(event->language ? event->language : "").isolatedCopy()]() mutable {
        task->handleEvent(type, error, status, utterance, isFinal, WTF::move(text), WTF::move(language));
    });
}

void SpeechRecognitionTaskHaiku::handleEvent(uint32_t type, int error, int status, uint32_t utterance, bool isFinal, String&& text, String&& language)
{
    ASSERT(isMainThread());
    // (an event that was on its way when the session ended)
    if (!m_session || m_state == State::Failed || m_state == State::Done)
        return;

    switch (type) {
    case SUMMIT_SPEECH_EVENT_READY:
        SPEECH_TRACE("model %s, language %s", makeUTF8CString(text).legacyCStringPointer(), makeUTF8CString(language).legacyCStringPointer());
        break;

    case SUMMIT_SPEECH_EVENT_RESULT: {
        auto transcript = text.trim(isASCIIWhitespace<char16_t>);
        SPEECH_TRACE("utterance %u, %s: \"%s\"", utterance, isFinal ? "final" : "interim", makeUTF8CString(transcript).legacyCStringPointer());
        if (transcript.isEmpty() || isNonSpeechAnnotation(transcript))
            break;
        if (m_continuous) {
            // Every phrase that stands is a result of its own.
            if (isFinal || m_interimResults)
                sendResult(transcript, isFinal);
            break;
        }
        // One utterance, one final result, when it is over. Until then the
        // phrases that stand and the reading after them are one result that
        // is not final.
        if (isFinal) {
            m_finalText = m_finalText.isEmpty() ? transcript : makeString(m_finalText, ' ', transcript);
            if (m_interimResults && m_state == State::Listening)
                sendResult(m_finalText, false);
        } else if (m_interimResults)
            sendResult(m_finalText.isEmpty() ? transcript : makeString(m_finalText, ' ', transcript), false);
        break;
    }

    case SUMMIT_SPEECH_EVENT_UTTERANCE_DONE:
        if (status)
            fprintf(stderr, "Summit speech recognition: the recogniser failed on an utterance: %s\n", strerror(status));
        if (m_utterancesInProgress)
            --m_utterancesInProgress;
        completeIfReady();
        break;

    case SUMMIT_SPEECH_EVENT_ERROR: {
        auto errorType = SpeechRecognitionErrorType::Aborted;
        if (error == SUMMIT_SPEECH_NO_LANGUAGE)
            errorType = SpeechRecognitionErrorType::LanguageNotSupported;
        else if (error == SUMMIT_SPEECH_NO_MODEL || error == SUMMIT_SPEECH_MODEL_FAILED)
            errorType = SpeechRecognitionErrorType::ServiceNotAllowed;
        fail(errorType, makeString("Speech recognition: "_s, text));
        break;
    }
    }
}

void SpeechRecognitionTaskHaiku::audioAvailable(std::span<const float> samples, unsigned channels, double sampleRate)
{
    ASSERT(isMainThread());
    if (m_state != State::Listening || !m_session || !channels || sampleRate <= 0)
        return;
    Ref protectedThis { *this };

    size_t frames = samples.size() / channels;
    speechDownmixToMono(samples.data(), frames, channels, m_mono);

    if (!m_useEndpointer) {
        if (!m_utteranceOpen)
            speechStarted();
        feed(m_mono.data(), frames, sampleRate);
        return;
    }

    // In pieces of one frame of the endpointer, so that speech begins or
    // ends at most once in a piece.
    m_preRoll.setCapacity(static_cast<size_t>(sampleRate * preRollSeconds));
    size_t piece = std::max<size_t>(1, static_cast<size_t>(sampleRate * m_endpointer.settings().frameDuration));
    for (size_t offset = 0; offset < frames && m_state == State::Listening; offset += piece)
        process(m_mono.data() + offset, std::min(piece, frames - offset), sampleRate);
}

void SpeechRecognitionTaskHaiku::process(const float* samples, size_t count, double sampleRate)
{
    bool wasInSpeech = m_endpointer.isInSpeech();
    bool started = false;
    bool ended = false;
    m_endpointer.process(samples, count, sampleRate, [&](SpeechEndpointer::Event event, size_t) {
        if (event == SpeechEndpointer::Event::SpeechStart)
            started = true;
        else
            ended = true;
    });

    if (started) {
        SPEECH_TRACE("speech begins at %.2f s (level %.4f, background %.4f)", m_endpointer.secondsProcessed(), m_endpointer.lastLevel(), m_endpointer.noiseLevel());
        speechStarted();
        auto& before = m_preRoll.samples();
        feed(before.data(), before.size(), sampleRate);
        m_preRoll.clear();
        feed(samples, count, sampleRate);
    } else if (wasInSpeech)
        feed(samples, count, sampleRate);
    else
        m_preRoll.append(samples, count);

    if (ended) {
        SPEECH_TRACE("speech ends at %.2f s", m_endpointer.secondsProcessed());
        utteranceEnded();
    }
    if (m_state != State::Listening)
        return;

    if (m_endpointer.isInSpeech()) {
        // Sound that never pauses: a recognition of one utterance ends
        // anyway, with what the model makes of it.
        if (!m_continuous && m_endpointer.secondsInSpeech() >= m_maximumUtterance)
            utteranceEnded();
        return;
    }
    double quiet = m_endpointer.secondsSinceSpeech();
    if (!m_endpointer.everSpoke()) {
        if (quiet >= (m_continuous ? m_idleTimeout : m_noSpeechTimeout))
            fail(SpeechRecognitionErrorType::NoSpeech, "No speech was detected"_s);
    } else if (m_continuous && quiet >= m_idleTimeout) {
        SPEECH_TRACE("nothing was said for %.0f s: the recognition ends", quiet);
        finishListening(true);
    }
}

void SpeechRecognitionTaskHaiku::feed(const float* samples, size_t count, double sampleRate)
{
    if (!count || !m_session)
        return;
    // A failure also comes as an event, which ends the recognition.
    shimLibrary()->feed(m_session, samples, count, sampleRate);
}

void SpeechRecognitionTaskHaiku::speechStarted()
{
    m_utteranceOpen = true;
    if (m_sentSpeechStart)
        return;
    m_sentSpeechStart = true;
    send(SpeechRecognitionUpdate::create(m_identifier, SpeechRecognitionUpdateType::SoundStart));
    send(SpeechRecognitionUpdate::create(m_identifier, SpeechRecognitionUpdateType::SpeechStart));
}

void SpeechRecognitionTaskHaiku::utteranceEnded()
{
    if (m_utteranceOpen && m_session) {
        m_utteranceOpen = false;
        if (shimLibrary()->endUtterance(m_session))
            ++m_utterancesInProgress;
    }
    if (!m_continuous)
        finishListening(true);
}

void SpeechRecognitionTaskHaiku::finishListening(bool releaseAudio)
{
    if (m_state != State::Listening)
        return;
    m_state = State::Finishing;
    if (m_utteranceOpen && m_session) {
        m_utteranceOpen = false;
        if (shimLibrary()->endUtterance(m_session))
            ++m_utterancesInProgress;
    }
    sendSpeechEndIfNeeded();

    if (!releaseAudio) {
        m_audioReleased = true;
        completeIfReady();
        return;
    }
    // Capture stops from the run loop, not from inside the call that
    // delivered its audio; the end of the audio comes before the last
    // result and the end.
    callOnMainThread([protectedThis = Ref { *this }] {
        if (protectedThis->m_audioNoLongerNeeded)
            protectedThis->m_audioNoLongerNeeded();
        protectedThis->m_audioReleased = true;
        protectedThis->completeIfReady();
    });
}

void SpeechRecognitionTaskHaiku::completeIfReady()
{
    if (m_state != State::Finishing || !m_audioReleased || m_utterancesInProgress)
        return;
    Ref protectedThis { *this };
    if (!m_continuous) {
        if (!m_finalText.isEmpty())
            sendResult(m_finalText, true);
        else if (m_sentSpeechStart)
            send(SpeechRecognitionUpdate::create(m_identifier, SpeechRecognitionUpdateType::NoMatch));
    }
    closeSession();
    m_state = State::Done;
    sendEndIfNeeded();
}

void SpeechRecognitionTaskHaiku::audioWillEnd()
{
    ASSERT(isMainThread());
    Ref protectedThis { *this };
    sendSpeechEndIfNeeded();
}

void SpeechRecognitionTaskHaiku::stop()
{
    ASSERT(isMainThread());
    Ref protectedThis { *this };
    // Capture has stopped already. In the other states the end is on its
    // way, or follows the abort an error brings.
    if (m_state == State::Listening)
        finishListening(false);
}

void SpeechRecognitionTaskHaiku::abort()
{
    ASSERT(isMainThread());
    Ref protectedThis { *this };
    if (m_state == State::Done)
        return;
    if (m_session)
        shimLibrary()->cancel(m_session);
    closeSession();
    m_state = State::Done;
    sendSpeechEndIfNeeded();
    sendEndIfNeeded();
}

void SpeechRecognitionTaskHaiku::fail(SpeechRecognitionErrorType type, const String& message)
{
    if (m_state == State::Failed || m_state == State::Done)
        return;
    Ref protectedThis { *this };
    fprintf(stderr, "Summit speech recognition: %s\n", makeUTF8CString(message).legacyCStringPointer());
    if (m_session)
        shimLibrary()->cancel(m_session);
    closeSession();
    m_state = State::Failed;
    // Whoever gets the error aborts the recognition, which sends the end.
    send(SpeechRecognitionUpdate::createError(m_identifier, SpeechRecognitionError { type, message }));
}

void SpeechRecognitionTaskHaiku::send(const SpeechRecognitionUpdate& update)
{
    if (m_delegateCallback)
        m_delegateCallback(update);
}

void SpeechRecognitionTaskHaiku::sendResult(const String& transcript, bool isFinal)
{
    // The model gives one reading and no measure of how sure it is: a
    // result that stands counts as certain, one that may change as not.
    SpeechRecognitionAlternativeData alternative { transcript, isFinal ? 1. : 0. };
    SpeechRecognitionResultData result { { WTF::move(alternative) }, isFinal };
    send(SpeechRecognitionUpdate::createResult(m_identifier, { WTF::move(result) }));
}

void SpeechRecognitionTaskHaiku::sendSpeechEndIfNeeded()
{
    if (!m_sentSpeechStart || m_sentSpeechEnd)
        return;
    m_sentSpeechEnd = true;
    send(SpeechRecognitionUpdate::create(m_identifier, SpeechRecognitionUpdateType::SpeechEnd));
    send(SpeechRecognitionUpdate::create(m_identifier, SpeechRecognitionUpdateType::SoundEnd));
}

void SpeechRecognitionTaskHaiku::sendEndIfNeeded()
{
    if (m_sentEnd)
        return;
    m_sentEnd = true;
    SPEECH_TRACE("ended");
    send(SpeechRecognitionUpdate::create(m_identifier, SpeechRecognitionUpdateType::End));
}

} // namespace WebCore

#endif // PLATFORM(HAIKU) && ENABLE(MEDIA_STREAM)
