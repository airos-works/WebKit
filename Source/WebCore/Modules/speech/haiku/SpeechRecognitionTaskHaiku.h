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

#pragma once

#if PLATFORM(HAIKU) && ENABLE(MEDIA_STREAM)

#include "SpeechEndpointerHaiku.h"
#include "SpeechRecognitionConnectionClientIdentifier.h"
#include "SpeechRecognitionError.h"
#include <span>
#include <wtf/Function.h>
#include <wtf/ThreadSafeWeakPtr.h>
#include <wtf/text/WTFString.h>

struct summit_speech_event;
struct summit_speech_session;

namespace WebCore {

class SpeechRecognitionUpdate;

// One SpeechRecognition.start() on Haiku (Summit #159), in the process that
// captures the microphone (the browser's): the audio goes to the system's
// recogniser, a Whisper model the Neural Kit runs on this machine, through
// libsummitspeech.so (SpeechRecognitionShimHaiku.h), and what comes back
// becomes the updates of the Web Speech API.
//
// The recogniser does not tell speech from quiet, so this does
// (SpeechEndpointerHaiku.h): only speech goes to the model, as utterances
// that end with a pause. A recognition that is not continuous is one
// utterance: it ends by itself when the person stops speaking, with one
// final result. A continuous one gives a final result for every phrase the
// model completes, until the page stops it or nobody speaks for a minute.
//
// Everything here runs on the main thread, except the library's callback,
// which only passes its event on to the main thread.
class SpeechRecognitionTaskHaiku final : public ThreadSafeRefCountedAndCanMakeThreadSafeWeakPtr<SpeechRecognitionTaskHaiku, WTF::DestructionThread::MainRunLoop> {
public:
    using DelegateCallback = Function<void(const SpeechRecognitionUpdate&)>;

    // Whether this system has the recogniser: the library that binds it is
    // installed and loads (it does not where libneural.so is missing or is
    // older than the recogniser). Says nothing about models.
    static bool isAvailable();

    // Null, with the error for the page, when recognition cannot begin: no
    // recogniser on this system, no model installed, or none that could
    // know the language. `audioNoLongerNeeded` is called, later and on the
    // main thread, when a recognition ends by itself and capture can stop.
    static RefPtr<SpeechRecognitionTaskHaiku> create(SpeechRecognitionConnectionClientIdentifier, const String& language, bool continuous, bool interimResults, DelegateCallback&&, Function<void()>&& audioNoLongerNeeded, std::optional<SpeechRecognitionError>&);
    ~SpeechRecognitionTaskHaiku();

    // Captured audio, interleaved.
    void audioAvailable(std::span<const float>, unsigned channels, double sampleRate);
    // Capture is about to stop: the events that come before the end of the
    // audio are sent now.
    void audioWillEnd();
    // What was said so far is recognised, then the recognition ends.
    void stop();
    // The recognition ends at once, without a result.
    void abort();
    // Gives up the recogniser without telling anybody.
    void invalidate();
    // The end was sent (or nothing will be sent any more).
    bool hasEnded() const { return m_state == State::Done; }

private:
    SpeechRecognitionTaskHaiku(SpeechRecognitionConnectionClientIdentifier, bool continuous, bool interimResults, DelegateCallback&&, Function<void()>&& audioNoLongerNeeded);

    enum class State : uint8_t {
        // Audio is taken.
        Listening,
        // No more audio is taken; the utterances that were fed are
        // recognised, then the recognition ends.
        Finishing,
        // An error was sent; the end follows when the recognition is aborted.
        Failed,
        // The end was sent.
        Done
    };

    struct CallbackTarget;
    static void shimCallback(void* cookie, const summit_speech_event*);
    void handleEvent(uint32_t type, int error, int status, uint32_t utterance, bool isFinal, String&& text, String&& language);

    void process(const float* samples, size_t count, double sampleRate);
    void feed(const float* samples, size_t count, double sampleRate);
    void speechStarted();
    void utteranceEnded();
    void finishListening(bool releaseAudio);
    void completeIfReady();
    void fail(SpeechRecognitionErrorType, const String& message);
    void closeSession();

    void send(const SpeechRecognitionUpdate&);
    void sendResult(const String& transcript, bool isFinal);
    void sendSpeechEndIfNeeded();
    void sendEndIfNeeded();

    const SpeechRecognitionConnectionClientIdentifier m_identifier;
    const bool m_continuous;
    const bool m_interimResults;
    DelegateCallback m_delegateCallback;
    Function<void()> m_audioNoLongerNeeded;

    summit_speech_session* m_session { nullptr };
    CallbackTarget* m_callbackTarget { nullptr };

    State m_state { State::Listening };
    bool m_useEndpointer { true };
    SpeechEndpointer m_endpointer;
    SpeechPreRoll m_preRoll;
    std::vector<float> m_mono;
    // Audio went to the recogniser since the last utterance ended.
    bool m_utteranceOpen { false };
    // Capture has stopped (or was told to) after the last utterance.
    bool m_audioReleased { false };
    // Utterances that were ended and are still being recognised.
    unsigned m_utterancesInProgress { 0 };
    // Not continuous: the phrases of the utterance that stand.
    String m_finalText;
    double m_noSpeechTimeout { 8 };
    double m_idleTimeout { 60 };
    double m_maximumUtterance { 30 };
    bool m_sentSpeechStart { false };
    bool m_sentSpeechEnd { false };
    bool m_sentEnd { false };
};

} // namespace WebCore

#endif // PLATFORM(HAIKU) && ENABLE(MEDIA_STREAM)
