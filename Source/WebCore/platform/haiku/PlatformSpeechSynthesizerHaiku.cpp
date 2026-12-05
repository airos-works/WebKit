/*
 * Copyright (C) 2026 Haiku, Inc.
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

// speechSynthesis on Haiku (Summit #145): eSpeak NG (or classic eSpeak),
// loaded at run time so that it is not a build or package dependency, speaks
// into a buffer on a worker thread; a BSoundPlayer plays the buffer and
// reports start, word/sentence boundaries, pause/resume and the end on the
// main run loop as the audio reaches them. Without the library getVoices()
// is empty and speak() fails with an error event.
//
// SUMMIT_SPEECH_LIBRARY names another library file; SUMMIT_SPEECH_TRACE=1
// logs to stderr.

#include "config.h"
#include "PlatformSpeechSynthesizer.h"

#if ENABLE(SPEECH_SYNTHESIS) && PLATFORM(HAIKU)

#include "PlatformSpeechSynthesisUtterance.h"
#include "PlatformSpeechSynthesisVoice.h"
#include <SoundPlayer.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <mutex>
#include <thread>
#include <unicode/utf16.h>
#include <wtf/HashMap.h>
#include <wtf/RunLoop.h>
#include <wtf/TZoneMallocInlines.h>
#include <string>
#include <wtf/text/CString.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringHash.h>
#include <wtf/text/WTFString.h>

namespace WebCore {

namespace {

// The few declarations of eSpeak's speak_lib.h that are needed (the same in
// eSpeak 1.48 and eSpeak NG).
enum { EspeakOutputSynchronous = 2 };
enum { EspeakEventListTerminated = 0, EspeakEventWord = 1, EspeakEventSentence = 2, EspeakEventEnd = 5, EspeakEventMessageTerminated = 6 };
enum { EspeakRate = 1, EspeakVolume = 2, EspeakPitch = 3 };
enum { EspeakCharsUtf8 = 1, EspeakSsml = 0x10 };
enum { EspeakPositionCharacter = 1 };

struct EspeakEvent {
    int type;
    unsigned uniqueIdentifier;
    int textPosition;
    int length;
    int audioPosition;
    int sample;
    void* userData;
    union {
        int number;
        const char* name;
        char string[8];
    } id;
};

struct EspeakVoice {
    const char* name;
    const char* languages;
    const char* identifier;
    unsigned char gender;
    unsigned char age;
    unsigned char variant;
    unsigned char xx1;
    int score;
    void* spare;
};

using EspeakCallback = int (*)(short*, int, EspeakEvent*);

struct Espeak {
    int (*initialize)(int output, int bufferLength, const char* path, int options) { nullptr };
    void (*setSynthCallback)(EspeakCallback) { nullptr };
    int (*synth)(const void* text, size_t size, unsigned position, int positionType, unsigned endPosition, unsigned flags, unsigned* uniqueIdentifier, void* userData) { nullptr };
    int (*setParameter)(int parameter, int value, int relative) { nullptr };
    int (*setVoiceByName)(const char* name) { nullptr };
    const EspeakVoice** (*listVoices)(EspeakVoice*) { nullptr };
    int sampleRate { 0 };
};

bool traceEnabled()
{
    static const bool enabled = [] {
        const char* value = std::getenv("SUMMIT_SPEECH_TRACE");
        return value && !std::strcmp(value, "1");
    }();
    return enabled;
}

#define SPEECH_TRACE(...) do { if (traceEnabled()) { std::fprintf(stderr, "Summit speech: " __VA_ARGS__); std::fputc('\n', stderr); } } while (0)

// eSpeak keeps global state: one engine for the process, used by one
// utterance at a time (the worker holds this lock while it synthesizes).
std::mutex& engineLock()
{
    static std::mutex lock;
    return lock;
}

const Espeak* loadEspeak()
{
    static Espeak* engine = [] () -> Espeak* {
        Vector<const char*> names;
        if (const char* chosen = std::getenv("SUMMIT_SPEECH_LIBRARY"); chosen && *chosen)
            names.append(chosen);
        names.appendList({ "libespeak-ng.so.1", "libespeak-ng.so", "libespeak.so.1", "libespeak.so" });
        void* library = nullptr;
        for (auto* name : names) {
            if ((library = dlopen(name, RTLD_NOW | RTLD_LOCAL))) {
                SPEECH_TRACE("loaded %s", name);
                break;
            }
        }
        if (!library) {
            SPEECH_TRACE("no speech engine (eSpeak NG or eSpeak) is installed");
            return nullptr;
        }
        auto* espeak = new Espeak;
        espeak->initialize = reinterpret_cast<decltype(espeak->initialize)>(dlsym(library, "espeak_Initialize"));
        espeak->setSynthCallback = reinterpret_cast<decltype(espeak->setSynthCallback)>(dlsym(library, "espeak_SetSynthCallback"));
        espeak->synth = reinterpret_cast<decltype(espeak->synth)>(dlsym(library, "espeak_Synth"));
        espeak->setParameter = reinterpret_cast<decltype(espeak->setParameter)>(dlsym(library, "espeak_SetParameter"));
        espeak->setVoiceByName = reinterpret_cast<decltype(espeak->setVoiceByName)>(dlsym(library, "espeak_SetVoiceByName"));
        espeak->listVoices = reinterpret_cast<decltype(espeak->listVoices)>(dlsym(library, "espeak_ListVoices"));
        if (!espeak->initialize || !espeak->setSynthCallback || !espeak->synth || !espeak->setParameter || !espeak->setVoiceByName || !espeak->listVoices) {
            SPEECH_TRACE("the speech library lacks eSpeak's functions");
            delete espeak;
            return nullptr;
        }
        espeak->sampleRate = espeak->initialize(EspeakOutputSynchronous, 500, nullptr, 0);
        if (espeak->sampleRate <= 0) {
            SPEECH_TRACE("espeak_Initialize failed (%d): no voice data?", espeak->sampleRate);
            delete espeak;
            return nullptr;
        }
        SPEECH_TRACE("engine ready, %d Hz", espeak->sampleRate);
        return espeak;
    }();
    return engine;
}

constexpr auto uriPrefix = "urn:summit-tts:espeak:"_s;

// What one utterance produced and how far playback has got. The worker
// appends; the sound player's thread reads. Shared by both, so refcounted.
struct SpeechRun : public ThreadSafeRefCounted<SpeechRun> {
    struct Boundary {
        size_t sample;
        SpeechBoundary kind;
        unsigned charIndex;
        unsigned charLength;
    };

    std::mutex lock;
    Vector<int16_t> samples;
    Vector<Boundary> boundaries;
    size_t played { 0 };
    size_t nextBoundary { 0 };
    bool synthesisDone { false };
    bool failed { false };
    std::atomic<bool> cancelled { false };
    std::atomic<bool> paused { false };
    bool startReported { false };
    bool endReported { false };
    int sampleRate { 22050 };
    // UTF-8 byte offset -> UTF-16 index of the utterance text, for boundary
    // events (eSpeak counts characters of its UTF-8 input from 1).
    Vector<unsigned> utf16IndexOfCharacter;
};

thread_local SpeechRun* currentRun;

int synthCallback(short* wave, int count, EspeakEvent* events)
{
    SpeechRun* run = currentRun;
    if (!run)
        return 1;
    if (run->cancelled)
        return 1;
    std::lock_guard lock(run->lock);
    for (auto* event = events; event && event->type != EspeakEventListTerminated; ++event) {
        if (event->type != EspeakEventWord && event->type != EspeakEventSentence)
            continue;
        unsigned position = event->textPosition > 0 ? event->textPosition - 1 : 0;
        unsigned length = event->length > 0 ? event->length : 0;
        auto toUTF16 = [&](unsigned character) -> unsigned {
            if (run->utf16IndexOfCharacter.isEmpty())
                return character;
            return run->utf16IndexOfCharacter[std::min<size_t>(character, run->utf16IndexOfCharacter.size() - 1)];
        };
        unsigned start = toUTF16(position);
        unsigned end = toUTF16(position + length);
        // audio_position: milliseconds into this utterance's audio.
        size_t sample = static_cast<size_t>(std::max(event->audioPosition, 0)) * run->sampleRate / 1000;
        run->boundaries.append({ sample,
            event->type == EspeakEventWord ? SpeechBoundary::SpeechWordBoundary : SpeechBoundary::SpeechSentenceBoundary,
            start, end > start ? end - start : 0 });
    }
    if (wave && count > 0)
        run->samples.append(std::span<const int16_t>(wave, count));
    return 0;
}

} // namespace

class HaikuSpeechWrapper {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(HaikuSpeechWrapper);
    WTF_MAKE_NONCOPYABLE(HaikuSpeechWrapper);
public:
    explicit HaikuSpeechWrapper(PlatformSpeechSynthesizer& synthesizer)
        : m_synthesizer(synthesizer)
    {
    }

    ~HaikuSpeechWrapper()
    {
        stop(false);
    }

    Vector<Ref<PlatformSpeechSynthesisVoice>> voices();
    void speak(RefPtr<PlatformSpeechSynthesisUtterance>&&);
    void pause();
    void resume();
    void cancel();

private:
    static void playBuffer(void* cookie, void* buffer, size_t size, const media_raw_audio_format&);
    void pump();
    void stop(bool reportEnd);
    void finish(bool error);

    PlatformSpeechSynthesizer& m_synthesizer;
    HashMap<String, std::string> m_voiceNames;
    RefPtr<PlatformSpeechSynthesisUtterance> m_utterance;
    RefPtr<SpeechRun> m_run;
    std::unique_ptr<BSoundPlayer> m_player;
    std::unique_ptr<RunLoop::Timer> m_timer;
    bool m_reportedPause { false };
};

Vector<Ref<PlatformSpeechSynthesisVoice>> HaikuSpeechWrapper::voices()
{
    Vector<Ref<PlatformSpeechSynthesisVoice>> result;
    auto* espeak = loadEspeak();
    if (!espeak)
        return result;
    std::lock_guard lock(engineLock());
    const EspeakVoice** list = espeak->listVoices(nullptr);
    if (!list)
        return result;
    // The default voice is the first one of the user's language (the
    // locale's language part), else English.
    String preferred = "en"_s;
    if (const char* language = std::getenv("LANG"); language && *language && std::strcmp(language, "C")) {
        String locale = String::fromUTF8(language);
        size_t end = locale.find(+[](char16_t c) -> bool { return c == '.' || c == '@'; });
        if (end != notFound)
            locale = locale.left(end);
        preferred = makeStringByReplacingAll(locale, '_', '-');
    }
    bool defaultChosen = false;
    m_voiceNames.clear();
    for (size_t index = 0; list[index]; ++index) {
        const EspeakVoice* voice = list[index];
        if (!voice->name || !voice->languages)
            continue;
        // languages: a priority byte, then a NUL-terminated name; repeated,
        // ended by a zero priority byte.
        const char* entry = voice->languages;
        String language;
        if (*entry) {
            ++entry;
            language = String::fromUTF8(entry);
        }
        if (language.isEmpty())
            continue;
        // eSpeak writes "en-gb", "en-us"; BCP 47 wants the region upper case.
        size_t dash = language.find('-');
        if (dash != notFound && language.length() - dash - 1 == 2)
            language = makeString(language.left(dash + 1), language.substring(dash + 1).convertToASCIIUppercase());
        // Variants that only change the accent of another language
        // ("mb/mb-en1" MBROLA voices without their data) are skipped.
        String identifier = String::fromUTF8(voice->identifier ? voice->identifier : voice->name);
        if (identifier.startsWith("mb/"_s))
            continue;
        String name = String::fromUTF8(voice->name);
        String uri = makeString(uriPrefix, identifier);
        if (m_voiceNames.contains(uri))
            continue;
        bool isDefault = false;
        if (!defaultChosen && (equalIgnoringASCIICase(language, preferred) || language.startsWithIgnoringASCIICase(makeString(preferred, '-'))
            || equalIgnoringASCIICase(preferred.left(preferred.find('-')), language.left(language.find('-'))))) {
            isDefault = true;
            defaultChosen = true;
        }
        m_voiceNames.add(uri, std::string(voice->identifier ? voice->identifier : voice->name));
        result.append(PlatformSpeechSynthesisVoice::create(uri, makeString("eSpeak "_s, name), language, true, isDefault));
    }
    if (!defaultChosen && !result.isEmpty()) {
        for (auto& voice : result) {
            if (voice->lang().startsWithIgnoringASCIICase("en"_s)) {
                voice->setIsDefault(true);
                defaultChosen = true;
                break;
            }
        }
    }
    SPEECH_TRACE("%zu voices", result.size());
    return result;
}

void HaikuSpeechWrapper::speak(RefPtr<PlatformSpeechSynthesisUtterance>&& utterance)
{
    if (!utterance)
        return;
    stop(true);
    m_utterance = WTF::move(utterance);
    auto* espeak = loadEspeak();
    if (!espeak) {
        finish(true);
        return;
    }

    Ref run = adoptRef(*new SpeechRun);
    run->sampleRate = espeak->sampleRate;
    m_run = run.copyRef();
    m_reportedPause = false;

    String text = m_utterance->text();
    auto textUTF8 = makeUTF8CString(text);
    std::string utf8(textUTF8.legacyCStringPointer(), textUTF8.length());
    // Map eSpeak's character positions (code points) to UTF-16 indexes.
    {
        unsigned utf16 = 0;
        for (size_t i = 0; i < text.length();) {
            run->utf16IndexOfCharacter.append(utf16);
            char32_t c = text[i];
            unsigned width = (U16_IS_LEAD(c) && i + 1 < text.length() && U16_IS_TRAIL(text[i + 1])) ? 2 : 1;
            i += width;
            utf16 += width;
        }
        run->utf16IndexOfCharacter.append(utf16);
    }

    std::string voiceName;
    if (auto voice = m_utterance->voice()) {
        auto it = m_voiceNames.find(voice->voiceURI());
        if (it != m_voiceNames.end())
            voiceName = it->value;
    }
    if (voiceName.empty() && !m_utterance->lang().isEmpty()) {
        auto language = makeUTF8CString(m_utterance->lang().convertToASCIILowercase());
        voiceName.assign(language.legacyCStringPointer(), language.length());
    }

    // Web rate 1 = eSpeak's normal 175 words a minute (range 80-450);
    // pitch 0..2 -> 0..100 (50 normal); volume 0..1 -> 0..100.
    int rate = std::clamp(static_cast<int>(std::lround(175 * m_utterance->rate())), 80, 450);
    int pitch = std::clamp(static_cast<int>(std::lround(50 * m_utterance->pitch())), 0, 100);
    int volume = std::clamp(static_cast<int>(std::lround(100 * m_utterance->volume())), 0, 200);
    bool ssml = text.trim(isASCIIWhitespace<char16_t>).startsWith("<speak"_s);

    SPEECH_TRACE("speak %zu bytes, voice '%s', rate %d pitch %d volume %d%s", utf8.length(), voiceName.c_str(), rate, pitch, volume, ssml ? " (SSML)" : "");

    std::thread([run, espeak, utf8 = WTF::move(utf8), voiceName = WTF::move(voiceName), rate, pitch, volume, ssml] {
        int status = 0;
        {
            std::lock_guard lock(engineLock());
            if (!run->cancelled) {
                espeak->setSynthCallback(synthCallback);
                // The chosen voice, else the language without its region
                // ("de-at" -> "de"), else English.
                bool chosen = !voiceName.empty() && !espeak->setVoiceByName(voiceName.c_str());
                if (!chosen && voiceName.find('-') != std::string::npos)
                    chosen = !espeak->setVoiceByName(voiceName.substr(0, voiceName.find('-')).c_str());
                if (!chosen)
                    espeak->setVoiceByName("en");
                espeak->setParameter(EspeakRate, rate, 0);
                espeak->setParameter(EspeakPitch, pitch, 0);
                espeak->setParameter(EspeakVolume, volume, 0);
                currentRun = run.ptr();
                status = espeak->synth(utf8.data(), utf8.length() + 1, 0, EspeakPositionCharacter, 0,
                    EspeakCharsUtf8 | (ssml ? EspeakSsml : 0), nullptr, nullptr);
                currentRun = nullptr;
            }
        }
        std::lock_guard lock(run->lock);
        run->synthesisDone = true;
        if (status && !run->cancelled)
            run->failed = true;
    }).detach();

    media_raw_audio_format format = media_raw_audio_format::wildcard;
    format.frame_rate = espeak->sampleRate;
    format.channel_count = 1;
    format.format = media_raw_audio_format::B_AUDIO_SHORT;
    format.byte_order = B_MEDIA_HOST_ENDIAN;
    format.buffer_size = 1024;
    std::unique_ptr<BSoundPlayer> player(new BSoundPlayer(&format, "Summit speech", playBuffer, nullptr, this));
    if (player->InitCheck() != B_OK) {
        SPEECH_TRACE("no sound output");
        run->cancelled = true;
        finish(true);
        return;
    }
    m_player = WTF::move(player);
    m_player->Start();
    m_player->SetHasData(true);

    // Events are reported from the main run loop: the sound player's thread
    // only advances run->played.
    if (!m_timer)
        m_timer = makeUnique<RunLoop::Timer>(RunLoop::mainSingleton(), "SummitSpeech"_s, [this] { pump(); });
    m_timer->startRepeating(20_ms);
}

void HaikuSpeechWrapper::playBuffer(void* cookie, void* buffer, size_t size, const media_raw_audio_format&)
{
    auto* self = static_cast<HaikuSpeechWrapper*>(cookie);
    auto* output = static_cast<int16_t*>(buffer);
    size_t wanted = size / sizeof(int16_t);
    RefPtr run = self->m_run;
    size_t copied = 0;
    if (run && !run->paused && !run->cancelled) {
        std::lock_guard lock(run->lock);
        size_t available = run->samples.size() > run->played ? run->samples.size() - run->played : 0;
        copied = std::min(available, wanted);
        if (copied)
            std::memcpy(output, run->samples.span().subspan(run->played).data(), copied * sizeof(int16_t));
        run->played += copied;
    }
    if (copied < wanted)
        std::memset(output + copied, 0, (wanted - copied) * sizeof(int16_t));
}

void HaikuSpeechWrapper::pump()
{
    RefPtr run = m_run;
    if (!run || !m_utterance) {
        if (m_timer)
            m_timer->stop();
        return;
    }
    Vector<SpeechRun::Boundary> reached;
    bool done = false;
    bool failed = false;
    bool started = false;
    {
        std::lock_guard lock(run->lock);
        if (!run->startReported && (run->played > 0 || (run->synthesisDone && run->samples.isEmpty()))) {
            run->startReported = true;
            started = true;
        }
        while (run->nextBoundary < run->boundaries.size() && run->boundaries[run->nextBoundary].sample <= run->played)
            reached.append(run->boundaries[run->nextBoundary++]);
        failed = run->failed;
        done = run->synthesisDone && run->played >= run->samples.size();
    }
    RefPtr client = m_synthesizer.client();
    Ref utterance = *m_utterance;
    if (started && client)
        client->didStartSpeaking(utterance);
    for (auto& boundary : reached) {
        if (client)
            client->boundaryEventOccurred(utterance, boundary.kind, boundary.charIndex, boundary.charLength);
    }
    if (failed) {
        finish(true);
        return;
    }
    if (done)
        finish(false);
}

void HaikuSpeechWrapper::finish(bool error)
{
    RefPtr utterance = WTF::move(m_utterance);
    if (m_timer)
        m_timer->stop();
    if (m_player) {
        m_player->SetHasData(false);
        m_player->Stop();
        m_player = nullptr;
    }
    if (m_run)
        m_run->cancelled = true;
    m_run = nullptr;
    if (!utterance)
        return;
    RefPtr client = m_synthesizer.client();
    if (!client)
        return;
    if (error)
        client->speakingErrorOccurred(*utterance);
    else
        client->didFinishSpeaking(*utterance);
}

void HaikuSpeechWrapper::stop(bool reportEnd)
{
    if (!m_utterance && !m_run)
        return;
    if (m_run)
        m_run->cancelled = true;
    if (reportEnd)
        finish(false);
    else {
        if (m_timer)
            m_timer->stop();
        if (m_player) {
            m_player->Stop();
            m_player = nullptr;
        }
        m_run = nullptr;
        m_utterance = nullptr;
    }
}

void HaikuSpeechWrapper::pause()
{
    if (!m_run || !m_utterance || m_run->paused)
        return;
    m_run->paused = true;
    if (RefPtr client = m_synthesizer.client())
        client->didPauseSpeaking(*m_utterance);
}

void HaikuSpeechWrapper::resume()
{
    if (!m_run || !m_utterance || !m_run->paused)
        return;
    m_run->paused = false;
    if (RefPtr client = m_synthesizer.client())
        client->didResumeSpeaking(*m_utterance);
}

void HaikuSpeechWrapper::cancel()
{
    stop(true);
}

Ref<PlatformSpeechSynthesizer> PlatformSpeechSynthesizer::create(PlatformSpeechSynthesizerClient& client)
{
    return adoptRef(*new PlatformSpeechSynthesizer(client));
}

PlatformSpeechSynthesizer::PlatformSpeechSynthesizer(PlatformSpeechSynthesizerClient& client)
    : m_speechSynthesizerClient(client)
    , m_platformSpeechWrapper(makeUnique<HaikuSpeechWrapper>(*this))
{
}

PlatformSpeechSynthesizer::~PlatformSpeechSynthesizer() = default;

void PlatformSpeechSynthesizer::initializeVoiceList()
{
    m_voiceList = m_platformSpeechWrapper->voices();
}

void PlatformSpeechSynthesizer::pause()
{
    m_platformSpeechWrapper->pause();
}

void PlatformSpeechSynthesizer::resume()
{
    m_platformSpeechWrapper->resume();
}

void PlatformSpeechSynthesizer::speak(RefPtr<PlatformSpeechSynthesisUtterance>&& utterance)
{
    m_platformSpeechWrapper->speak(WTF::move(utterance));
}

void PlatformSpeechSynthesizer::cancel()
{
    m_platformSpeechWrapper->cancel();
}

void PlatformSpeechSynthesizer::resetState()
{
    m_platformSpeechWrapper->cancel();
}

} // namespace WebCore

#endif // ENABLE(SPEECH_SYNTHESIS) && PLATFORM(HAIKU)
