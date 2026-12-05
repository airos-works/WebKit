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

#if ENABLE(MEDIA_STREAM) && PLATFORM(HAIKU)

#include "CaptureDevice.h"
#include "CaptureDeviceManager.h"
#include "DisplayCaptureManager.h"
#include "RealtimeMediaSource.h"
#include "RealtimeMediaSourceCapabilities.h"
#include "RealtimeMediaSourceFactory.h"
#include "RealtimeMediaSourceSettings.h"
#include "RealtimeVideoCaptureSource.h"
#include <MediaDefs.h>
#include <wtf/Condition.h>
#include <wtf/Lock.h>
#include <wtf/MediaTime.h>
#include <wtf/Threading.h>

namespace WebCore {

class HaikuCaptureConnection;
class HaikuSharedCamera;
class HaikuSharedMicrophone;
class VideoFrameHaiku;

// Cameras (video) or microphones (audio) the Media Kit has: the default one
// first.
class HaikuCaptureDeviceManager final : public CaptureDeviceManager {
public:
    static HaikuCaptureDeviceManager& cameras();
    static HaikuCaptureDeviceManager& microphones();

    const Vector<CaptureDevice>& captureDevices() final;
    void computeCaptureDevices(CompletionHandler<void()>&&) final;

    // The Media Kit says a capture device came or went: both lists again.
    static void mediaDevicesChanged();

private:
    friend class NeverDestroyed<HaikuCaptureDeviceManager>;
    explicit HaikuCaptureDeviceManager(CaptureDevice::DeviceType type)
        : m_type(type)
    {
    }
    void refresh();

    CaptureDevice::DeviceType m_type;
    Vector<CaptureDevice> m_devices;
    bool m_computed { false };
};

// The screens app_server draws and the windows on the current workspace, for
// getDisplayMedia(): the browser asks which one the person wants to share, so
// the list is part of the request.
class HaikuDisplayCaptureDeviceManager final : public DisplayCaptureManager {
public:
    static HaikuDisplayCaptureDeviceManager& singleton();

    const Vector<CaptureDevice>& captureDevices() final;
    void computeCaptureDevices(CompletionHandler<void()>&&) final;
    bool requiresCaptureDevicesEnumeration() const final { return true; }

private:
    friend class NeverDestroyed<HaikuDisplayCaptureDeviceManager>;
    HaikuDisplayCaptureDeviceManager() = default;
    void refresh();

    Vector<CaptureDevice> m_devices;
};

// A camera, through a consumer node of ours connected to it. It sends B_RGB32
// pictures of the size asked for; they go out as I420. The sources of one
// camera in this process share the connection (HaikuSharedCamera).
class HaikuVideoCaptureSource final : public RealtimeVideoCaptureSource {
public:
    static CaptureSourceOrError create(const CaptureDevice&, MediaDeviceHashSalts&&, const MediaConstraints*, std::optional<PageIdentifier>);
    ~HaikuVideoCaptureSource();

    const RealtimeMediaSourceCapabilities& capabilities() final;
    const RealtimeMediaSourceSettings& settings() final;

private:
    HaikuVideoCaptureSource(const CaptureDevice&, MediaDeviceHashSalts&&, std::optional<PageIdentifier>);

    bool isCaptureSource() const final { return true; }
    CaptureDevice::DeviceType deviceType() const final { return CaptureDevice::DeviceType::Camera; }
    void startProducingData() final;
    void stopProducingData() final;
    void settingsDidChange(OptionSet<RealtimeMediaSourceSettings::Flag>) final;
    void generatePresets() final;
    bool canResizeVideoFrames() const final { return true; }
    void applyFrameRateAndZoomWithPreset(double, double, std::optional<VideoPreset>&&) final;
    void configurationChanged() final;

    friend class HaikuSharedCamera;
    void connect();
    void disconnect();
    // The size to ask the camera for.
    IntSize requestedSize() const;
    // On the consumer's thread: whether this source takes the next picture
    // (it is producing, not muted, and one is due at its frame rate).
    bool wantsPicture(MonotonicTime);
    // `fitTo` is empty when the camera runs at this source's size; else the
    // camera runs larger for another source and the picture is cut and
    // scaled to it.
    void pictureReceived(VideoFrameHaiku&, IntSize fitTo);

    bool m_connected { false };
    std::optional<RealtimeMediaSourceCapabilities> m_capabilities;
    std::optional<RealtimeMediaSourceSettings> m_currentSettings;
    // Pictures are dropped to keep to the frame rate asked for.
    MonotonicTime m_lastPicture;
};

// A screen, or a window, read from app_server on a thread of its own at the
// frame rate asked for. A window is followed as it moves and resizes. Where
// app_server can draw a covered window's content for us (air/OS:
// BPrivate::read_window_bitmap()), the window is shared without what covers
// it, and its tab is green while it is shared; elsewhere the screen under the
// window is read, with what covers it (BScreen::ReadBitmap).
class HaikuDisplayCaptureSource final : public RealtimeVideoCaptureSource {
public:
    static CaptureSourceOrError create(const CaptureDevice&, MediaDeviceHashSalts&&, const MediaConstraints*, std::optional<PageIdentifier>);
    ~HaikuDisplayCaptureSource();

    const RealtimeMediaSourceCapabilities& capabilities() final;
    const RealtimeMediaSourceSettings& settings() final;

private:
    HaikuDisplayCaptureSource(const CaptureDevice&, int32_t screenId, int32_t windowToken, IntSize, MediaDeviceHashSalts&&, std::optional<PageIdentifier>);

    bool isCaptureSource() const final { return true; }
    CaptureDevice::DeviceType deviceType() const final { return m_windowToken >= 0 ? CaptureDevice::DeviceType::Window : CaptureDevice::DeviceType::Screen; }
    void startProducingData() final;
    void stopProducingData() final;
    void generatePresets() final;
    bool canResizeVideoFrames() const final { return true; }
    void configurationChanged() final;
    void settingsDidChange(OptionSet<RealtimeMediaSourceSettings::Flag>) final;

    void captureLoop();

    const int32_t m_screenId;
    // The window's app_server token, or -1 for the whole screen.
    const int32_t m_windowToken;
    const IntSize m_screenSize;
    // The window's tab shows it is shared (kWindowActionCaptureStart sent).
    bool m_windowMarked { false };
    RefPtr<Thread> m_thread;
    Lock m_lock;
    Condition m_condition;
    bool m_running WTF_GUARDED_BY_LOCK(m_lock) { false };
    std::atomic<double> m_captureFrameRate { 15 };
    std::atomic<int> m_outputWidth { 0 };
    std::atomic<int> m_outputHeight { 0 };
    std::optional<RealtimeMediaSourceCapabilities> m_capabilities;
    std::optional<RealtimeMediaSourceSettings> m_currentSettings;
};

// A microphone (or a sound card's input), through a consumer node of ours.
// Samples go out as interleaved float (HaikuAudioData). The sources of one
// input in this process share the connection (HaikuSharedMicrophone).
// Destroyed on the main run loop: the last reference can be dropped on the
// capture node's thread, which cannot stop and disconnect its own node.
class HaikuAudioCaptureSource final : public RealtimeMediaSource, public ThreadSafeRefCountedAndCanMakeThreadSafeWeakPtr<HaikuAudioCaptureSource, WTF::DestructionThread::MainRunLoop> {
public:
    static CaptureSourceOrError create(const CaptureDevice&, MediaDeviceHashSalts&&, const MediaConstraints*, std::optional<PageIdentifier>);
    ~HaikuAudioCaptureSource();

    WTF_ABSTRACT_THREAD_SAFE_REF_COUNTED_AND_CAN_MAKE_WEAK_PTR_IMPL;

    const RealtimeMediaSourceCapabilities& capabilities() final;
    const RealtimeMediaSourceSettings& settings() final;

private:
    HaikuAudioCaptureSource(const CaptureDevice&, MediaDeviceHashSalts&&, std::optional<PageIdentifier>);

    bool isCaptureSource() const final { return true; }
    CaptureDevice::DeviceType deviceType() const final { return CaptureDevice::DeviceType::Microphone; }
    void startProducingData() final;
    void stopProducingData() final;
    void settingsDidChange(OptionSet<RealtimeMediaSourceSettings::Flag>) final;
    void configurationChanged() final;

    friend class HaikuSharedMicrophone;
    void disconnect();
    bool wantsVoiceProcessing() const { return m_voiceProcessing; }
    // On the consumer's thread: the input's samples, interleaved float,
    // through voice processing when this source wants it.
    void samplesReceived(std::span<const float>, unsigned channels, double rate);

    void sendSamples(std::span<float>, unsigned channels, double rate);

    bool m_connected { false };
    Vector<float> m_samples;
    std::atomic<bool> m_voiceProcessing { false };
    uint64_t m_framesSent { 0 };
    MediaTime m_baseTime { MediaTime::invalidTime() };
    std::atomic<float> m_gain { 1 };
    std::optional<RealtimeMediaSourceCapabilities> m_capabilities;
    std::optional<RealtimeMediaSourceSettings> m_currentSettings;
};

// What the computer plays, for getDisplayMedia({ audio: true }): the system
// mixer's "Mixer Monitor" output (air/OS, docs/airos/AUDIO-CAPTURE.md), a
// copy of every buffer the mixer sends to the sound card, recorded through a
// consumer node of ours. The mixer sends nothing while nothing plays; the
// track then carries silence, so its time keeps up with the clock. One
// program records the monitor at a time. SUMMIT_SYSTEM_AUDIO_CAPTURE=0 never
// offers it.
class HaikuSystemAudioCaptureSource final : public RealtimeMediaSource, public ThreadSafeRefCountedAndCanMakeThreadSafeWeakPtr<HaikuSystemAudioCaptureSource, WTF::DestructionThread::MainRunLoop> {
public:
    static CaptureSourceOrError create(const CaptureDevice&, MediaDeviceHashSalts&&, const MediaConstraints*, std::optional<PageIdentifier>);
    // The device getDisplayMedia() offers when the monitor can be recorded
    // now: there is a sound card and no other program records it. Main
    // thread (it asks the media_server).
    static std::optional<CaptureDevice> availableDevice();
    ~HaikuSystemAudioCaptureSource();

    WTF_ABSTRACT_THREAD_SAFE_REF_COUNTED_AND_CAN_MAKE_WEAK_PTR_IMPL;

    const RealtimeMediaSourceCapabilities& capabilities() final;
    const RealtimeMediaSourceSettings& settings() final;

private:
    HaikuSystemAudioCaptureSource(const CaptureDevice&, MediaDeviceHashSalts&&, std::optional<PageIdentifier>);

    bool isCaptureSource() const final { return true; }
    CaptureDevice::DeviceType deviceType() const final { return CaptureDevice::DeviceType::SystemAudio; }
    void startProducingData() final;
    void stopProducingData() final;
    void settingsDidChange(OptionSet<RealtimeMediaSourceSettings::Flag>) final;
    void configurationChanged() final;

    // Main thread. False, with the reason, when the monitor cannot be
    // recorded (no sound card, another program records it).
    bool connect(String& error);
    void disconnect();
    // On the consumer's thread.
    void buffersReceived(const void*, size_t, const media_format&);
    // On a thread of its own while producing: silence for the time the mixer
    // sends nothing.
    void silenceLoop();
    void sendSamples(std::span<float>, unsigned channels, double rate) WTF_REQUIRES_LOCK(m_sendLock);

    std::unique_ptr<HaikuCaptureConnection> m_connection;
    RefPtr<Thread> m_silenceThread;
    Lock m_lock;
    Condition m_condition;
    bool m_running WTF_GUARDED_BY_LOCK(m_lock) { false };

    Lock m_sendLock;
    Vector<float> m_samples WTF_GUARDED_BY_LOCK(m_sendLock);
    Vector<float> m_silence WTF_GUARDED_BY_LOCK(m_sendLock);
    unsigned m_channels WTF_GUARDED_BY_LOCK(m_sendLock) { 0 };
    double m_rate WTF_GUARDED_BY_LOCK(m_sendLock) { 0 };
    // The time of the first sample sent at this rate, and the frames sent since.
    MediaTime m_baseTime WTF_GUARDED_BY_LOCK(m_sendLock) { MediaTime::invalidTime() };
    MonotonicTime m_baseClock WTF_GUARDED_BY_LOCK(m_sendLock);
    uint64_t m_framesSent WTF_GUARDED_BY_LOCK(m_sendLock) { 0 };
    MonotonicTime m_lastBuffer WTF_GUARDED_BY_LOCK(m_sendLock);
    // Since when silence stands in for the mixer's buffers, or nothing.
    MonotonicTime m_silenceSince WTF_GUARDED_BY_LOCK(m_sendLock);
    std::atomic<float> m_gain { 1 };
    std::optional<RealtimeMediaSourceCapabilities> m_capabilities;
    std::optional<RealtimeMediaSourceSettings> m_currentSettings;
};

// A recording in place of the microphone, for speech recognition only
// (Summit #159, docs/speech-recognition.md): with
// SUMMIT_RECOGNITION_WAV=<file> in the browser's environment,
// SpeechRecognition hears that WAV file instead of the microphone, on
// machines with or without one: played once, in real time, from the moment
// a recognition starts, and followed by silence. A testing aid: nothing else
// (getUserMedia(), the list of devices) ever sees it, and without the
// variable nothing here is used.
class HaikuSpeechTestAudioSource final : public RealtimeMediaSource, public ThreadSafeRefCountedAndCanMakeThreadSafeWeakPtr<HaikuSpeechTestAudioSource, WTF::DestructionThread::MainRunLoop> {
public:
    // The device that stands for the recording; nothing when the variable
    // is not set.
    static std::optional<CaptureDevice> device();
    static bool isTestDevice(const CaptureDevice&);
    // Reads the file: an error when it is not a WAV file that can be read.
    static CaptureSourceOrError create(const CaptureDevice&, MediaDeviceHashSalts&&, std::optional<PageIdentifier>);
    ~HaikuSpeechTestAudioSource();

    WTF_ABSTRACT_THREAD_SAFE_REF_COUNTED_AND_CAN_MAKE_WEAK_PTR_IMPL;

    const RealtimeMediaSourceCapabilities& capabilities() final;
    const RealtimeMediaSourceSettings& settings() final;

private:
    struct Recording;
    HaikuSpeechTestAudioSource(const CaptureDevice&, MediaDeviceHashSalts&&, std::optional<PageIdentifier>, std::unique_ptr<Recording>&&);

    bool isCaptureSource() const final { return true; }
    CaptureDevice::DeviceType deviceType() const final { return CaptureDevice::DeviceType::Microphone; }
    void startProducingData() final;
    void stopProducingData() final;

    // On a thread of its own while producing.
    void playLoop();

    const std::unique_ptr<Recording> m_recording;
    RefPtr<Thread> m_thread;
    Lock m_lock;
    Condition m_condition;
    bool m_running WTF_GUARDED_BY_LOCK(m_lock) { false };
    std::optional<RealtimeMediaSourceCapabilities> m_capabilities;
    std::optional<RealtimeMediaSourceSettings> m_currentSettings;
};

class HaikuAudioCaptureFactory final : public AudioCaptureFactory {
public:
    static HaikuAudioCaptureFactory& singleton();
private:
    CaptureSourceOrError createAudioCaptureSource(const CaptureDevice&, MediaDeviceHashSalts&&, const MediaConstraints*, std::optional<PageIdentifier>) final;
    CaptureDeviceManager& audioCaptureDeviceManager() final { return HaikuCaptureDeviceManager::microphones(); }
    const Vector<CaptureDevice>& speakerDevices() const final { return m_speakers; }
    Vector<CaptureDevice> m_speakers;
};

class HaikuVideoCaptureFactory final : public VideoCaptureFactory {
public:
    static HaikuVideoCaptureFactory& singleton();
private:
    CaptureSourceOrError createVideoCaptureSource(const CaptureDevice&, MediaDeviceHashSalts&&, const MediaConstraints*, std::optional<PageIdentifier>) final;
    CaptureDeviceManager& videoCaptureDeviceManager() final { return HaikuCaptureDeviceManager::cameras(); }
};

class HaikuDisplayCaptureFactory final : public DisplayCaptureFactory {
public:
    static HaikuDisplayCaptureFactory& singleton();
private:
    CaptureSourceOrError createDisplayCaptureSource(const CaptureDevice&, MediaDeviceHashSalts&&, const MediaConstraints*, std::optional<PageIdentifier>) final;
    DisplayCaptureManager& displayCaptureDeviceManager() final { return HaikuDisplayCaptureDeviceManager::singleton(); }
};

} // namespace WebCore

#endif // ENABLE(MEDIA_STREAM) && PLATFORM(HAIKU)
