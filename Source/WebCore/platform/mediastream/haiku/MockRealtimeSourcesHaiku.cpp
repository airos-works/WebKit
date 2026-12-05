/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

// WebKit's mock camera and microphone for Haiku: the shared mock sources draw
// their picture and timing, these hand it on as Haiku video frames and
// interleaved float samples. WebDriver sessions capture from them (the
// MockCaptureDevicesEnabled preference), so capture tests do not depend on
// the machine's devices (#188).

#include "config.h"

#if ENABLE(MEDIA_STREAM) && PLATFORM(HAIKU)

#include "HaikuAudioData.h"
#include "ImageBuffer.h"
#include "MediaConstraints.h"
#include "MockRealtimeAudioSource.h"
#include "MockRealtimeMediaSourceCenter.h"
#include "MockRealtimeVideoSource.h"
#include "PixelBuffer.h"
#include "VideoFrameHaiku.h"
#include <cmath>
#include <numbers>
#include <wtf/MonotonicTime.h>

WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <libyuv.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END

namespace WebCore {

class MockRealtimeVideoSourceHaiku final : public MockRealtimeVideoSource {
public:
    static Ref<MockRealtimeVideoSourceHaiku> create(String&& deviceID, AtomString&& name, MediaDeviceHashSalts&& hashSalts, std::optional<PageIdentifier> pageIdentifier)
    {
        return adoptRef(*new MockRealtimeVideoSourceHaiku(WTF::move(deviceID), WTF::move(name), WTF::move(hashSalts), pageIdentifier));
    }

private:
    MockRealtimeVideoSourceHaiku(String&& deviceID, AtomString&& name, MediaDeviceHashSalts&& hashSalts, std::optional<PageIdentifier> pageIdentifier)
        : MockRealtimeVideoSource(WTF::move(deviceID), WTF::move(name), WTF::move(hashSalts), pageIdentifier)
    {
    }

    // On the source's frame thread, with the picture just drawn.
    void updateSampleBuffer() final
    {
        RefPtr imageBuffer = imageBufferInternal();
        if (!imageBuffer)
            return;
        auto size = imageBuffer->truncatedLogicalSize();
        if (size.isEmpty())
            return;
        auto pixels = imageBuffer->getPixelBuffer({ AlphaPremultiplication::Premultiplied, PixelFormat::BGRA8, ColorSpace::SRGB() }, { { }, size });
        if (!pixels)
            return;

        auto time = MediaTime::createWithDouble(MonotonicTime::now().secondsSinceEpoch().value());
        auto frame = VideoFrameHaiku::create(VideoFrameHaiku::Format::I420, size, time, false, videoFrameRotation());
        auto& y = frame->plane(0);
        auto& u = frame->plane(1);
        auto& v = frame->plane(2);
        // libyuv's ARGB is B, G, R, A in memory.
        if (libyuv::ARGBToI420(pixels->bytes().data(), 4 * size.width(), y.data, y.stride, u.data, u.stride, v.data, v.stride, size.width(), size.height()))
            return;
        dispatchVideoFrameToObservers(frame.get(), { });
    }
};

CaptureSourceOrError MockRealtimeVideoSource::create(String&& deviceID, AtomString&& name, MediaDeviceHashSalts&& hashSalts, const MediaConstraints* constraints, std::optional<PageIdentifier> pageIdentifier)
{
    if (!MockRealtimeMediaSourceCenter::mockDeviceWithPersistentID(deviceID))
        return CaptureSourceOrError({ "No mock camera device"_s, MediaAccessDenialReason::PermissionDenied });

    Ref<RealtimeMediaSource> source = MockRealtimeVideoSourceHaiku::create(WTF::move(deviceID), WTF::move(name), WTF::move(hashSalts), pageIdentifier);
    if (constraints) {
        if (auto error = source->applyConstraints(*constraints))
            return CaptureSourceOrError(CaptureSourceError { error->invalidConstraint });
    }
    return source;
}

// A bip and a bop a second apart over a quiet hum, as the other ports' mock
// microphones play, mono.
class MockRealtimeAudioSourceHaiku final : public MockRealtimeAudioSource {
public:
    static Ref<MockRealtimeAudioSourceHaiku> create(String&& deviceID, AtomString&& name, MediaDeviceHashSalts&& hashSalts, std::optional<PageIdentifier> pageIdentifier)
    {
        return adoptRef(*new MockRealtimeAudioSourceHaiku(WTF::move(deviceID), WTF::move(name), WTF::move(hashSalts), pageIdentifier));
    }

private:
    MockRealtimeAudioSourceHaiku(String&& deviceID, AtomString&& name, MediaDeviceHashSalts&& hashSalts, std::optional<PageIdentifier> pageIdentifier)
        : MockRealtimeAudioSource(WTF::move(deviceID), WTF::move(name), WTF::move(hashSalts), pageIdentifier)
    {
    }

    static constexpr double bipBopDuration = 0.07;
    static constexpr double bipBopVolume = 0.5;
    static constexpr double bipFrequency = 1500;
    static constexpr double bopFrequency = 500;
    static constexpr double humFrequency = 150;
    static constexpr double humVolume = 0.1;
    static constexpr double noiseFrequency = 3000;
    static constexpr double noiseVolume = 0.05;

    static void addTone(double amplitude, double frequency, double rate, uint64_t start, std::span<float> destination)
    {
        double step = 2 * std::numbers::pi * frequency / rate;
        for (size_t i = 0; i < destination.size(); ++i)
            destination[i] += amplitude * std::sin((start + i) * step);
    }

    void settingsDidChange(OptionSet<RealtimeMediaSourceSettings::Flag> flags) final
    {
        MockRealtimeAudioSource::settingsDidChange(flags);
        reconfigure();
    }

    void reconfigure()
    {
        double rate = sampleRate();
        if (rate <= 0)
            return;
        m_rate = rate;
        size_t count = 2 * rate;
        m_bipBop.fill(0, count);
        size_t toneCount = std::min<size_t>(std::ceil(bipBopDuration * rate), static_cast<size_t>(rate));
        addTone(bipBopVolume, bipFrequency, rate, 0, m_bipBop.mutableSpan().first(toneCount));
        addTone(bipBopVolume, bopFrequency, rate, 0, m_bipBop.mutableSpan().subspan(static_cast<size_t>(rate), toneCount));
        if (!echoCancellation())
            addTone(noiseVolume, noiseFrequency, rate, 0, m_bipBop.mutableSpan());
    }

    // On the main thread, every renderInterval().
    void render(Seconds delta) final
    {
        if (m_bipBop.isEmpty() || m_rate != sampleRate())
            reconfigure();
        if (m_bipBop.isEmpty() || !isProducingData())
            return;

        size_t frames = std::lround(delta.seconds() * m_rate);
        if (!frames)
            return;
        m_samples.resize(frames * m_channelCount);
        m_mono.fill(0.f, frames);
        auto mono = m_mono.mutableSpan();
        if (!muted()) {
            for (size_t i = 0; i < frames; ++i)
                mono[i] = m_bipBop[(m_framesRendered + i) % m_bipBop.size()];
            addTone(humVolume, humFrequency, m_rate, m_framesRendered, mono);
        }
        for (size_t i = 0; i < frames; ++i) {
            for (unsigned channel = 0; channel < m_channelCount; ++channel)
                m_samples[i * m_channelCount + channel] = mono[i];
        }

        auto time = MediaTime(m_framesRendered * 1000000 / uint64_t(m_rate), 1000000);
        m_framesRendered += frames;
        HaikuAudioData data(m_samples.span(), m_channelCount, MonotonicTime::now() - delta);
        HaikuAudioStreamDescription description(m_rate, m_channelCount);
        audioSamplesAvailable(time, data, description, frames);
    }

    Vector<float> m_bipBop;
    Vector<float> m_samples;
    Vector<float> m_mono;
    double m_rate { 0 };
    uint64_t m_framesRendered { 0 };
};

CaptureSourceOrError MockRealtimeAudioSource::create(String&& deviceID, AtomString&& name, MediaDeviceHashSalts&& hashSalts, const MediaConstraints* constraints, std::optional<PageIdentifier> pageIdentifier)
{
    if (!MockRealtimeMediaSourceCenter::mockDeviceWithPersistentID(deviceID))
        return CaptureSourceOrError({ "No mock microphone device"_s, MediaAccessDenialReason::PermissionDenied });

    Ref<RealtimeMediaSource> source = MockRealtimeAudioSourceHaiku::create(WTF::move(deviceID), WTF::move(name), WTF::move(hashSalts), pageIdentifier);
    if (constraints) {
        if (auto error = source->applyConstraints(*constraints))
            return CaptureSourceOrError(CaptureSourceError { error->invalidConstraint });
    }
    return source;
}

} // namespace WebCore

#endif // ENABLE(MEDIA_STREAM) && PLATFORM(HAIKU)
