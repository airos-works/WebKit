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

// The platform half of SpeechRecognizer on Haiku (Summit #159): the audio
// the capture source hands over goes to a SpeechRecognitionTaskHaiku, which
// has the system's recogniser turn it into the updates of the Web Speech API.

#include "config.h"
#include "SpeechRecognizer.h"

#if PLATFORM(HAIKU) && ENABLE(MEDIA_STREAM)

#include "AudioStreamDescription.h"
#include "HaikuAudioData.h"
#include "SpeechRecognitionTaskHaiku.h"
#include "SpeechRecognitionUpdate.h"
#include <wtf/MediaTime.h>

namespace WebCore {

bool SpeechRecognizer::platformRecognizerAvailable()
{
    return SpeechRecognitionTaskHaiku::isAvailable();
}

void SpeechRecognizer::dataCaptured(const MediaTime&, const PlatformAudioData& data, const AudioStreamDescription& description, size_t)
{
    RefPtr task = m_task;
    auto* audio = dynamicDowncast<HaikuAudioData>(data);
    if (!task || !audio)
        return;
    task->audioAvailable(audio->samples(), audio->channelCount(), description.sampleRate());
}

// The recogniser is the system's whether or not capture devices are mocked
// (as they are under WebDriver): there is no mock recogniser on this port.
// One alternative per result is all the model gives, whatever the page asks.
bool SpeechRecognizer::startRecognition(bool, SpeechRecognitionConnectionClientIdentifier identifier, const String& localeIdentifier, bool continuous, bool interimResults, uint64_t)
{
    if (RefPtr task = std::exchange(m_task, nullptr))
        task->invalidate();
    m_startError = std::nullopt;
    m_task = SpeechRecognitionTaskHaiku::create(identifier, localeIdentifier, continuous, interimResults, [weakThis = WeakPtr { *this }](const SpeechRecognitionUpdate& update) {
        if (weakThis)
            weakThis->m_delegateCallback(update);
    }, [weakThis = WeakPtr { *this }] {
        // The recognition ended by itself: the microphone is let go.
        if (weakThis)
            weakThis->stopCapture();
    }, m_startError);
    return !!m_task;
}

void SpeechRecognizer::stopRecognition()
{
    RefPtr task = m_task;
    if (!task) {
        m_delegateCallback(SpeechRecognitionUpdate::create(clientIdentifier(), SpeechRecognitionUpdateType::End));
        return;
    }
    // The recognition ended by itself a moment ago: its end was sent, and
    // nothing else will come that makes this object inactive.
    if (task->hasEnded()) {
        m_state = State::Inactive;
        return;
    }
    task->stop();
}

void SpeechRecognizer::abortRecognition()
{
    RefPtr task = m_task;
    if (!task) {
        m_delegateCallback(SpeechRecognitionUpdate::create(clientIdentifier(), SpeechRecognitionUpdateType::End));
        return;
    }
    if (task->hasEnded()) {
        m_state = State::Inactive;
        return;
    }
    task->abort();
}

} // namespace WebCore

#endif // PLATFORM(HAIKU) && ENABLE(MEDIA_STREAM)
