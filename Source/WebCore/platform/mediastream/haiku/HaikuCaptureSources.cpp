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

#include "config.h"
#include "HaikuCaptureSources.h"

#if ENABLE(MEDIA_STREAM) && PLATFORM(HAIKU)

#include "HaikuAudioData.h"
#include "HaikuCaptureNode.h"
#include "HaikuSystemAudioCapture.h"
#include "HaikuVoiceProcessing.h"
#include "MediaConstraints.h"
#include "RealtimeMediaSourceCenter.h"
#include "SpeechEndpointerHaiku.h"
#include "VideoFrameHaiku.h"
#include <Application.h>
#include <Bitmap.h>
#include <Handler.h>
#include <InterfaceDefs.h>
#include <MediaRoster.h>
#include <Rect.h>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <interface/Screen.h>
#include <private/interface/WindowInfo.h>
#include <wtf/FileSystem.h>
#include <wtf/HashMap.h>
#include <wtf/MainThread.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringHash.h>
#include <wtf/text/StringToIntegerConversion.h>

WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <libyuv.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END

namespace WebCore {

// air/OS: app_server draws a covered window's whole content for a capture
// (BPrivate::read_window_bitmap(), absent on other systems), and shows on the
// window's tab that it is shared (do_window_action() with these actions;
// other systems ignore them).
using ReadWindowBitmapFunction = status_t (*)(int32, BBitmap*, bigtime_t, bool*);
static ReadWindowBitmapFunction readWindowBitmapFunction()
{
    static ReadWindowBitmapFunction function = [] {
        void* symbol = dlsym(RTLD_DEFAULT, "_ZN8BPrivate18read_window_bitmapEiP7BBitmaplPb");
        if (!symbol) {
            if (void* libbe = dlopen("libbe.so", RTLD_LAZY))
                symbol = dlsym(libbe, "_ZN8BPrivate18read_window_bitmapEiP7BBitmaplPb");
        }
        return reinterpret_cast<ReadWindowBitmapFunction>(symbol);
    }();
    return function;
}
static constexpr int32 windowActionCaptureStart = 'wcap';
static constexpr int32 windowActionCaptureStop = 'wcp0';

static MediaTime currentMediaTime()
{
    return MediaTime::createWithDouble(MonotonicTime::now().secondsSinceEpoch().value());
}

// Device lists.

HaikuCaptureDeviceManager& HaikuCaptureDeviceManager::cameras()
{
    static NeverDestroyed<HaikuCaptureDeviceManager> manager(CaptureDevice::DeviceType::Camera);
    return manager;
}

HaikuCaptureDeviceManager& HaikuCaptureDeviceManager::microphones()
{
    static NeverDestroyed<HaikuCaptureDeviceManager> manager(CaptureDevice::DeviceType::Microphone);
    return manager;
}

// Whether two device lists name the same devices in the same order.
// WebCore's haveDevicesChanged() answers "changed" for two equal lists (it
// looks for a device whose enabled state differs and reports a change when
// there is none), so it cannot decide whether to announce a change: with it,
// each announcement made the observers enumerate again, which announced
// again, five times a second for as long as a page listened for
// devicechange, and that page's handler opened and closed the camera and
// microphone each time.
static bool sameDevices(const Vector<CaptureDevice>& a, const Vector<CaptureDevice>& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t index = 0; index < a.size(); ++index) {
        auto& x = a[index];
        auto& y = b[index];
        if (x.persistentId() != y.persistentId() || x.label() != y.label() || x.enabled() != y.enabled() || x.isDefault() != y.isDefault())
            return false;
    }
    return true;
}

// The Media Kit announces cameras and sound devices coming and going as
// B_MEDIA_FLAVORS_CHANGED (the webcam and multi_audio add-ons, on air/OS and
// in Haiku since 2026), to watchers on a looper: the application's here. The
// lists are taken again then, and once more a second later, for a driver
// that publishes its device after the notice; only a list that differs is
// announced as devicechange. SUMMIT_MEDIA_DEVICE_WATCH=0 leaves it to the
// next time a page asks.
class MediaDeviceWatcherHaiku final : public BHandler {
public:
    MediaDeviceWatcherHaiku()
        : BHandler("capture device watcher")
    {
    }

    static void start()
    {
        static bool started;
        if (std::exchange(started, true))
            return;
        if (const char* value = getenv("SUMMIT_MEDIA_DEVICE_WATCH"); value && !strcmp(value, "0"))
            return;
        BMediaRoster* roster = BMediaRoster::Roster();
        if (!be_app || !roster || !be_app->Lock())
            return;
        auto* watcher = new MediaDeviceWatcherHaiku;
        be_app->AddHandler(watcher);
        be_app->Unlock();
        if (roster->StartWatching(BMessenger(watcher), B_MEDIA_FLAVORS_CHANGED) != B_OK) {
            if (be_app->Lock()) {
                be_app->RemoveHandler(watcher);
                be_app->Unlock();
            }
            delete watcher;
        }
    }

    void MessageReceived(BMessage* message) final
    {
        if (message->what != B_MEDIA_FLAVORS_CHANGED) {
            BHandler::MessageReceived(message);
            return;
        }
        callOnMainThread([] {
            HaikuCaptureDeviceManager::mediaDevicesChanged();
            RunLoop::mainSingleton().dispatchAfter(1_s, [] {
                HaikuCaptureDeviceManager::mediaDevicesChanged();
            });
        });
    }
};

void HaikuCaptureDeviceManager::mediaDevicesChanged()
{
    for (auto* manager : { &cameras(), &microphones() }) {
        if (manager->m_computed)
            manager->refresh();
    }
}

void HaikuCaptureDeviceManager::refresh()
{
    MediaDeviceWatcherHaiku::start();
    Vector<CaptureDevice> devices;
    auto type = m_type == CaptureDevice::DeviceType::Camera ? B_MEDIA_RAW_VIDEO : B_MEDIA_RAW_AUDIO;
    for (auto& input : haikuMediaInputs(type)) {
        CaptureDevice device(input.persistentId, m_type, input.label);
        device.setEnabled(true);
        device.setIsDefault(input.isDefault);
        devices.append(WTF::move(device));
    }
    // Only a list that differs from the last one is announced (also when
    // the Media Kit's notice brought no change). The first list is not a
    // change.
    bool changed = m_computed && !sameDevices(m_devices, devices);
    m_computed = true;
    m_devices = WTF::move(devices);
    if (changed)
        deviceChanged();
}

const Vector<CaptureDevice>& HaikuCaptureDeviceManager::captureDevices()
{
    if (!m_computed)
        refresh();
    return m_devices;
}

void HaikuCaptureDeviceManager::computeCaptureDevices(CompletionHandler<void()>&& callback)
{
    refresh();
    callback();
}

HaikuDisplayCaptureDeviceManager& HaikuDisplayCaptureDeviceManager::singleton()
{
    static NeverDestroyed<HaikuDisplayCaptureDeviceManager> manager;
    return manager;
}

void HaikuDisplayCaptureDeviceManager::refresh()
{
    m_devices.clear();
    BScreen screen(B_MAIN_SCREEN_ID);
    unsigned index = 0;
    while (screen.IsValid()) {
        ++index;
        BRect frame = screen.Frame();
        auto label = makeString("Screen "_s, index, " ("_s, int(frame.IntegerWidth()) + 1, " x "_s, int(frame.IntegerHeight()) + 1, ')');
        CaptureDevice device(makeString("haiku-screen:"_s, screen.ID().id), CaptureDevice::DeviceType::Screen, label);
        device.setEnabled(true);
        device.setIsDefault(index == 1);
        m_devices.append(WTF::move(device));
        if (screen.SetToNext() != B_OK)
            break;
    }

    // The windows on the current workspace, front to back: those that are
    // shown, not minimized, of some size, and not the desktop or Deskbar.
    int32* tokens = nullptr;
    int32 count = 0;
    if (BPrivate::get_window_order(current_workspace(), &tokens, &count) != B_OK || !tokens)
        return;
    for (int32 index = 0; index < count; ++index) {
        client_window_info* info = get_window_info(tokens[index]);
        if (!info)
            continue;
        int width = info->window_right - info->window_left + 1;
        int height = info->window_bottom - info->window_top + 1;
        String title = String::fromUTF8(info->name);
        bool shareable = info->show_hide_level <= 0 && !info->is_mini && width >= 64 && height >= 48
            && !title.isEmpty() && title != "Deskbar"_s && title != "Desktop"_s;
        if (shareable) {
            CaptureDevice device(makeString("haiku-window:"_s, info->server_token), CaptureDevice::DeviceType::Window, makeString("Window: "_s, title));
            device.setEnabled(true);
            m_devices.append(WTF::move(device));
        }
        free(info);
    }
    free(tokens);
}

const Vector<CaptureDevice>& HaikuDisplayCaptureDeviceManager::captureDevices()
{
    refresh();
    return m_devices;
}

void HaikuDisplayCaptureDeviceManager::computeCaptureDevices(CompletionHandler<void()>&& callback)
{
    refresh();
    callback();
}

// Factories.

HaikuAudioCaptureFactory& HaikuAudioCaptureFactory::singleton()
{
    static NeverDestroyed<HaikuAudioCaptureFactory> factory;
    return factory;
}

CaptureSourceOrError HaikuAudioCaptureFactory::createAudioCaptureSource(const CaptureDevice& device, MediaDeviceHashSalts&& hashSalts, const MediaConstraints* constraints, std::optional<PageIdentifier> pageIdentifier)
{
    if (device.type() == CaptureDevice::DeviceType::SystemAudio)
        return HaikuSystemAudioCaptureSource::create(device, WTF::move(hashSalts), constraints, pageIdentifier);
    return HaikuAudioCaptureSource::create(device, WTF::move(hashSalts), constraints, pageIdentifier);
}

HaikuVideoCaptureFactory& HaikuVideoCaptureFactory::singleton()
{
    static NeverDestroyed<HaikuVideoCaptureFactory> factory;
    return factory;
}

CaptureSourceOrError HaikuVideoCaptureFactory::createVideoCaptureSource(const CaptureDevice& device, MediaDeviceHashSalts&& hashSalts, const MediaConstraints* constraints, std::optional<PageIdentifier> pageIdentifier)
{
    return HaikuVideoCaptureSource::create(device, WTF::move(hashSalts), constraints, pageIdentifier);
}

HaikuDisplayCaptureFactory& HaikuDisplayCaptureFactory::singleton()
{
    static NeverDestroyed<HaikuDisplayCaptureFactory> factory;
    return factory;
}

CaptureSourceOrError HaikuDisplayCaptureFactory::createDisplayCaptureSource(const CaptureDevice& device, MediaDeviceHashSalts&& hashSalts, const MediaConstraints* constraints, std::optional<PageIdentifier> pageIdentifier)
{
    return HaikuDisplayCaptureSource::create(device, WTF::move(hashSalts), constraints, pageIdentifier);
}

// Devices shared by the sources that capture from them.
//
// A camera's node and a sound card's input serve one consumer at a time, and
// pages ask for the same device several times at once: the Teams device
// check asks for the microphone four times and for the camera five times as
// it starts, keeps the first streams and asks again with the devices' ids,
// and every request but the first failed with NotReadableError (20 October
// 2026). Other browsers hand out as many streams of a device as a page asks
// for. So this process connects to each device once, for all its sources;
// their tracks stop and change on their own. Pages in other processes still
// find the device in use.

class HaikuSharedCamera {
    WTF_MAKE_NONCOPYABLE(HaikuSharedCamera);
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(HaikuSharedCamera);
public:
    // Main thread, all of them.
    static HaikuSharedCamera& forDevice(const String& persistentId, const String& label);
    static HaikuSharedCamera* existing(const String& persistentId);
    // Forgets the camera when it has no sources left (which disconnects it).
    static void releaseIfUnused(const String& persistentId);

    HaikuSharedCamera(const String& persistentId, const String& label)
        : m_persistentId(persistentId)
        , m_label(label)
    {
    }

    ~HaikuSharedCamera()
    {
        // Before the members its handler uses.
        m_connection = nullptr;
    }

    // False when the camera cannot be connected; the source is not added.
    bool addSource(HaikuVideoCaptureSource&, IntSize);
    void setSourceSize(HaikuVideoCaptureSource&, IntSize);
    void removeSource(HaikuVideoCaptureSource&);

private:
    struct Source {
        ThreadSafeWeakPtr<HaikuVideoCaptureSource> source;
        const HaikuVideoCaptureSource* identity;
        IntSize size;
    };

    bool hasSources();
    IntSize largestSize();
    bool update();
    bool connect(IntSize);
    void failSources();
    void pictureReceived(const void*, size_t, const media_format&);

    const String m_persistentId;
    const String m_label;
    std::unique_ptr<HaikuCaptureConnection> m_connection;
    Lock m_lock;
    Vector<Source> m_sources WTF_GUARDED_BY_LOCK(m_lock);
    // The size asked of the camera.
    IntSize m_connectedSize WTF_GUARDED_BY_LOCK(m_lock);
};

static HashMap<String, std::unique_ptr<HaikuSharedCamera>>& sharedCameras()
{
    ASSERT(isMainThread());
    static NeverDestroyed<HashMap<String, std::unique_ptr<HaikuSharedCamera>>> cameras;
    return cameras;
}

HaikuSharedCamera& HaikuSharedCamera::forDevice(const String& persistentId, const String& label)
{
    return *sharedCameras().ensure(persistentId, [&] {
        return makeUnique<HaikuSharedCamera>(persistentId, label);
    }).iterator->value;
}

HaikuSharedCamera* HaikuSharedCamera::existing(const String& persistentId)
{
    return sharedCameras().get(persistentId);
}

void HaikuSharedCamera::releaseIfUnused(const String& persistentId)
{
    auto iterator = sharedCameras().find(persistentId);
    if (iterator != sharedCameras().end() && !iterator->value->hasSources())
        sharedCameras().remove(iterator);
}

bool HaikuSharedCamera::hasSources()
{
    Locker locker { m_lock };
    return !m_sources.isEmpty();
}

IntSize HaikuSharedCamera::largestSize()
{
    Locker locker { m_lock };
    IntSize largest;
    for (auto& source : m_sources) {
        if (int64_t(source.size.width()) * source.size.height() > int64_t(largest.width()) * largest.height())
            largest = source.size;
    }
    return largest;
}

bool HaikuSharedCamera::addSource(HaikuVideoCaptureSource& source, IntSize size)
{
    {
        Locker locker { m_lock };
        m_sources.append({ ThreadSafeWeakPtr { source }, &source, size });
    }
    if (update())
        return true;
    {
        Locker locker { m_lock };
        m_sources.removeFirstMatching([&](auto& entry) {
            return entry.identity == &source;
        });
    }
    // The others lost the camera with it.
    failSources();
    return false;
}

void HaikuSharedCamera::setSourceSize(HaikuVideoCaptureSource& source, IntSize size)
{
    {
        Locker locker { m_lock };
        for (auto& entry : m_sources) {
            if (entry.identity == &source)
                entry.size = size;
        }
    }
    if (!update())
        failSources();
}

void HaikuSharedCamera::removeSource(HaikuVideoCaptureSource& source)
{
    {
        Locker locker { m_lock };
        m_sources.removeFirstMatching([&](auto& entry) {
            return entry.identity == &source;
        });
    }
    if (!hasSources()) {
        m_connection = nullptr;
        return;
    }
    if (!update())
        failSources();
}

// The camera runs at the largest size its sources ask for; the others get
// its pictures cut and scaled to theirs. A new size is a new connection, and
// when the camera cannot give it, the last one is kept.
bool HaikuSharedCamera::update()
{
    auto size = largestSize();
    if (size.isEmpty())
        return false;
    std::optional<IntSize> previous;
    {
        Locker locker { m_lock };
        if (m_connection && size == m_connectedSize)
            return true;
        if (m_connection)
            previous = m_connectedSize;
    }
    // The camera has one output: free it first.
    m_connection = nullptr;
    if (connect(size))
        return true;
    return previous && connect(*previous);
}

bool HaikuSharedCamera::connect(IntSize size)
{
    auto input = haikuMediaInputWithId(B_MEDIA_RAW_VIDEO, m_persistentId);
    if (!input)
        return false;

    media_format format;
    format.type = B_MEDIA_RAW_VIDEO;
    format.u.raw_video = media_raw_video_format::wildcard;
    format.u.raw_video.display.format = B_RGB32;
    format.u.raw_video.display.line_width = size.width();
    format.u.raw_video.display.line_count = size.height();

    {
        Locker locker { m_lock };
        m_connectedSize = size;
    }
    String error;
    // Destroying the connection waits for its handler, so it never outlives
    // this object.
    m_connection = HaikuCaptureConnection::connect(input->node, format, [this](const void* data, size_t bytes, const media_format& format, bigtime_t) {
        pictureReceived(data, bytes, format);
    }, error);
    if (!m_connection) {
        fprintf(stderr, "Summit: camera \"%s\": %s\n", makeUTF8CString(m_label).legacyCStringPointer(), makeUTF8CString(error).legacyCStringPointer());
        return false;
    }
    return true;
}

// Ends the tracks of a camera that could not be connected again.
void HaikuSharedCamera::failSources()
{
    Vector<ThreadSafeWeakPtr<HaikuVideoCaptureSource>> sources;
    {
        Locker locker { m_lock };
        for (auto& entry : m_sources)
            sources.append(entry.source);
    }
    for (auto& source : sources) {
        callOnMainThread([source = WTF::move(source)] {
            if (RefPtr protectedSource = source.get())
                protectedSource->captureFailed();
        });
    }
}

// `picture` cut to the shape of `size` around its middle and scaled to it.
static RefPtr<VideoFrameHaiku> fitPicture(const VideoFrameHaiku& picture, IntSize size)
{
    auto from = picture.size();
    if (size.isEmpty() || from.isEmpty())
        return nullptr;
    int width = from.width();
    int height = from.height();
    if (int64_t(width) * size.height() > int64_t(height) * size.width())
        width = std::max(2, int(int64_t(height) * size.width() / size.height()) & ~1);
    else
        height = std::max(2, int(int64_t(width) * size.height() / size.width()) & ~1);
    // Even, so the chroma planes line up.
    int left = ((from.width() - width) / 2) & ~1;
    int top = ((from.height() - height) / 2) & ~1;

    auto result = VideoFrameHaiku::create(VideoFrameHaiku::Format::I420, size, picture.presentationTime());
    auto& y = picture.plane(0);
    auto& u = picture.plane(1);
    auto& v = picture.plane(2);
    auto& toY = result->plane(0);
    auto& toU = result->plane(1);
    auto& toV = result->plane(2);
    if (libyuv::I420Scale(y.data + top * y.stride + left, y.stride, u.data + (top / 2) * u.stride + left / 2, u.stride,
        v.data + (top / 2) * v.stride + left / 2, v.stride, width, height,
        toY.data, toY.stride, toU.data, toU.stride, toV.data, toV.stride, size.width(), size.height(), libyuv::kFilterBox))
        return nullptr;
    return result;
}

void HaikuSharedCamera::pictureReceived(const void* data, size_t bytes, const media_format& format)
{
    Locker locker { m_lock };
    auto now = MonotonicTime::now();
    Vector<std::pair<RefPtr<HaikuVideoCaptureSource>, IntSize>, 4> takers;
    for (auto& entry : m_sources) {
        RefPtr source = entry.source.get();
        if (source && source->wantsPicture(now))
            takers.append({ WTF::move(source), entry.size == m_connectedSize ? IntSize() : entry.size });
    }
    if (takers.isEmpty())
        return;

    auto& video = format.u.raw_video;
    int width = video.display.line_width;
    int height = video.display.line_count;
    if (width <= 0 || height <= 0)
        return;
    auto picture = VideoFrameHaiku::create(VideoFrameHaiku::Format::I420, { width, height }, currentMediaTime());
    auto& y = picture->plane(0);
    auto& u = picture->plane(1);
    auto& v = picture->plane(2);
    int status = -1;
    switch (video.display.format) {
    case B_RGB32:
    case B_RGBA32: {
        size_t rowBytes = video.display.bytes_per_row ? video.display.bytes_per_row : 4 * width;
        if (bytes < rowBytes * height)
            return;
        status = libyuv::ARGBToI420(static_cast<const uint8_t*>(data), rowBytes, y.data, y.stride, u.data, u.stride, v.data, v.stride, width, height);
        break;
    }
    case B_YCbCr422: {
        size_t rowBytes = video.display.bytes_per_row ? video.display.bytes_per_row : 2 * width;
        if (bytes < rowBytes * height)
            return;
        status = libyuv::YUY2ToI420(static_cast<const uint8_t*>(data), rowBytes, y.data, y.stride, u.data, u.stride, v.data, v.stride, width, height);
        break;
    }
    default:
        break;
    }
    if (status)
        return;

    for (auto& [source, fitTo] : takers)
        source->pictureReceived(picture.get(), fitTo);
}

class HaikuSharedMicrophone {
    WTF_MAKE_NONCOPYABLE(HaikuSharedMicrophone);
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(HaikuSharedMicrophone);
public:
    // Main thread, all of them.
    static HaikuSharedMicrophone& forDevice(const String& persistentId, const String& label);
    static HaikuSharedMicrophone* existing(const String& persistentId);
    static void releaseIfUnused(const String& persistentId);

    HaikuSharedMicrophone(const String& persistentId, const String& label)
        : m_persistentId(persistentId)
        , m_label(label)
    {
    }

    ~HaikuSharedMicrophone()
    {
        // Before the members its handler uses.
        m_connection = nullptr;
    }

    // False when the input cannot be connected; the source is not added.
    bool addSource(HaikuAudioCaptureSource&);
    void removeSource(HaikuAudioCaptureSource&);
    double sampleRate() const { return m_connection ? m_connection->format().u.raw_audio.frame_rate : 0; }

private:
    struct Source {
        ThreadSafeWeakPtr<HaikuAudioCaptureSource> source;
        const HaikuAudioCaptureSource* identity;
    };

    bool hasSources();
    void samplesReceived(const void*, size_t, const media_format&);

    const String m_persistentId;
    const String m_label;
    std::unique_ptr<HaikuCaptureConnection> m_connection;
    Lock m_lock;
    Vector<Source> m_sources WTF_GUARDED_BY_LOCK(m_lock);
    // On the consumer's thread only.
    Vector<float> m_samples;
    // Samples waiting for a whole 10 ms chunk when voice processing is on.
    Vector<float> m_pending;
    Vector<float> m_unprocessed;
};

static HashMap<String, std::unique_ptr<HaikuSharedMicrophone>>& sharedMicrophones()
{
    ASSERT(isMainThread());
    static NeverDestroyed<HashMap<String, std::unique_ptr<HaikuSharedMicrophone>>> microphones;
    return microphones;
}

HaikuSharedMicrophone& HaikuSharedMicrophone::forDevice(const String& persistentId, const String& label)
{
    return *sharedMicrophones().ensure(persistentId, [&] {
        return makeUnique<HaikuSharedMicrophone>(persistentId, label);
    }).iterator->value;
}

HaikuSharedMicrophone* HaikuSharedMicrophone::existing(const String& persistentId)
{
    return sharedMicrophones().get(persistentId);
}

void HaikuSharedMicrophone::releaseIfUnused(const String& persistentId)
{
    auto iterator = sharedMicrophones().find(persistentId);
    if (iterator != sharedMicrophones().end() && !iterator->value->hasSources())
        sharedMicrophones().remove(iterator);
}

bool HaikuSharedMicrophone::hasSources()
{
    Locker locker { m_lock };
    return !m_sources.isEmpty();
}

bool HaikuSharedMicrophone::addSource(HaikuAudioCaptureSource& source)
{
    if (!m_connection) {
        auto input = haikuMediaInputWithId(B_MEDIA_RAW_AUDIO, m_persistentId);
        if (!input)
            return false;
        media_format format;
        format.type = B_MEDIA_RAW_AUDIO;
        format.u.raw_audio = media_raw_audio_format::wildcard;
        String error;
        // Destroying the connection waits for its handler, so it never
        // outlives this object.
        m_connection = HaikuCaptureConnection::connect(input->node, format, [this](const void* data, size_t bytes, const media_format& format, bigtime_t) {
            samplesReceived(data, bytes, format);
        }, error);
        if (!m_connection) {
            fprintf(stderr, "Summit: microphone \"%s\": %s\n", makeUTF8CString(m_label).legacyCStringPointer(), makeUTF8CString(error).legacyCStringPointer());
            return false;
        }
    }
    Locker locker { m_lock };
    m_sources.append({ ThreadSafeWeakPtr { source }, &source });
    return true;
}

void HaikuSharedMicrophone::removeSource(HaikuAudioCaptureSource& source)
{
    {
        Locker locker { m_lock };
        m_sources.removeFirstMatching([&](auto& entry) {
            return entry.identity == &source;
        });
    }
    if (!hasSources())
        m_connection = nullptr;
}

void HaikuSharedMicrophone::samplesReceived(const void* data, size_t bytes, const media_format& format)
{
    auto& audio = format.u.raw_audio;
    unsigned channels = audio.channel_count;
    double rate = audio.frame_rate;
    if (!channels || rate <= 0)
        return;

    size_t sampleSize = audio.format & media_raw_audio_format::B_AUDIO_SIZE_MASK;
    if (!sampleSize)
        return;
    size_t frames = bytes / sampleSize / channels;
    if (!frames)
        return;
    size_t sampleCount = frames * channels;
    m_samples.resize(sampleCount);

    switch (audio.format) {
    case media_raw_audio_format::B_AUDIO_FLOAT: {
        auto* in = static_cast<const float*>(data);
        for (size_t i = 0; i < sampleCount; ++i)
            m_samples[i] = in[i];
        break;
    }
    case media_raw_audio_format::B_AUDIO_INT: {
        auto* in = static_cast<const int32_t*>(data);
        for (size_t i = 0; i < sampleCount; ++i)
            m_samples[i] = in[i] / 2147483648.0f;
        break;
    }
    case media_raw_audio_format::B_AUDIO_SHORT: {
        auto* in = static_cast<const int16_t*>(data);
        for (size_t i = 0; i < sampleCount; ++i)
            m_samples[i] = in[i] / 32768.0f;
        break;
    }
    case media_raw_audio_format::B_AUDIO_CHAR: {
        auto* in = static_cast<const int8_t*>(data);
        for (size_t i = 0; i < sampleCount; ++i)
            m_samples[i] = in[i] / 128.0f;
        break;
    }
    case media_raw_audio_format::B_AUDIO_UCHAR: {
        auto* in = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < sampleCount; ++i)
            m_samples[i] = (int(in[i]) - 128) / 128.0f;
        break;
    }
    default:
        return;
    }

    Locker locker { m_lock };
    Vector<std::pair<RefPtr<HaikuAudioCaptureSource>, bool>, 4> takers;
    bool anyProcessed = false;
    bool anyUnprocessed = false;
    for (auto& entry : m_sources) {
        RefPtr source = entry.source.get();
        if (!source || !source->isProducingData())
            continue;
        bool processed = source->wantsVoiceProcessing();
        (processed ? anyProcessed : anyUnprocessed) = true;
        takers.append({ WTF::move(source), processed });
    }

    // Voice processing keeps the state of one stream: the samples go through
    // it once, whatever the number of sources that want it.
    if (!anyProcessed || rate != std::floor(rate) || std::fmod(rate, 100)) {
        m_pending.clear();
        for (auto& [source, processed] : takers)
            source->samplesReceived(m_samples.span(), channels, rate);
        return;
    }

    // Voice processing takes 10 ms at a time.
    m_pending.append(m_samples.span());
    size_t chunk = static_cast<size_t>(rate / 100) * channels;
    size_t offset = 0;
    while (m_pending.size() - offset >= chunk) {
        auto samples = m_pending.mutableSpan().subspan(offset, chunk);
        if (anyUnprocessed) {
            m_unprocessed.clear();
            m_unprocessed.append(samples);
        }
        HaikuVoiceProcessing::singleton().processCapture(samples, channels, static_cast<unsigned>(rate), true, true, true);
        for (auto& [source, processed] : takers)
            source->samplesReceived(processed ? std::span<const float> { samples } : std::span<const float> { m_unprocessed.span() }, channels, rate);
        offset += chunk;
    }
    if (offset)
        m_pending.removeAt(0, offset);
}

// Camera.

CaptureSourceOrError HaikuVideoCaptureSource::create(const CaptureDevice& device, MediaDeviceHashSalts&& hashSalts, const MediaConstraints* constraints, std::optional<PageIdentifier> pageIdentifier)
{
    auto source = adoptRef(*new HaikuVideoCaptureSource(device, WTF::move(hashSalts), pageIdentifier));
    if (constraints) {
        if (auto error = source->applyConstraints(*constraints))
            return CaptureSourceOrError(CaptureSourceError { error->invalidConstraint });
    }
    return CaptureSourceOrError(WTF::move(source));
}

HaikuVideoCaptureSource::HaikuVideoCaptureSource(const CaptureDevice& device, MediaDeviceHashSalts&& hashSalts, std::optional<PageIdentifier> pageIdentifier)
    : RealtimeVideoCaptureSource(device, WTF::move(hashSalts), pageIdentifier)
{
    // What a page gets without asking: 640x480 at 30, as other browsers.
    setIntrinsicSize({ 640, 480 }, false);
    setFrameRate(30);
}

HaikuVideoCaptureSource::~HaikuVideoCaptureSource()
{
    disconnect();
}

void HaikuVideoCaptureSource::generatePresets()
{
    // The camera's add-on scales or crops to any size (the next larger mode of
    // the camera); these are the sizes pages ask for.
    static constexpr std::array<IntSize, 11> sizes { {
        { 160, 120 }, { 320, 180 }, { 320, 240 }, { 424, 240 }, { 640, 360 }, { 640, 480 },
        { 848, 480 }, { 960, 540 }, { 1280, 720 }, { 1600, 900 }, { 1920, 1080 },
    } };
    Vector<VideoPreset> presets;
    for (auto& size : sizes)
        presets.append(VideoPreset { { size, { { 1, 30 } } } });
    setSupportedPresets(WTF::move(presets));
}

void HaikuVideoCaptureSource::applyFrameRateAndZoomWithPreset(double, double, std::optional<VideoPreset>&& preset)
{
    if (preset)
        setIntrinsicSize(preset->size());
}

const RealtimeMediaSourceCapabilities& HaikuVideoCaptureSource::capabilities()
{
    if (!m_capabilities) {
        RealtimeMediaSourceCapabilities capabilities(settings().supportedConstraints());
        capabilities.setDeviceId(hashedId());
        updateCapabilities(capabilities);
        capabilities.addFacingMode(VideoFacingMode::Unknown);
        m_capabilities = WTF::move(capabilities);
    }
    return *m_capabilities;
}

const RealtimeMediaSourceSettings& HaikuVideoCaptureSource::settings()
{
    if (!m_currentSettings) {
        RealtimeMediaSourceSettings settings;
        settings.setDeviceId(hashedId());
        RealtimeMediaSourceSupportedConstraints supportedConstraints;
        supportedConstraints.setSupportsDeviceId(true);
        supportedConstraints.setSupportsFacingMode(true);
        supportedConstraints.setSupportsWidth(true);
        supportedConstraints.setSupportsHeight(true);
        supportedConstraints.setSupportsAspectRatio(true);
        supportedConstraints.setSupportsFrameRate(true);
        settings.setSupportedConstraints(supportedConstraints);
        m_currentSettings = WTF::move(settings);
    }
    m_currentSettings->setWidth(size().width());
    m_currentSettings->setHeight(size().height());
    m_currentSettings->setFrameRate(frameRate());
    m_currentSettings->setFacingMode(facingMode());
    return *m_currentSettings;
}

void HaikuVideoCaptureSource::configurationChanged()
{
    m_currentSettings = std::nullopt;
    m_capabilities = std::nullopt;
    RealtimeMediaSource::configurationChanged();
}

void HaikuVideoCaptureSource::settingsDidChange(OptionSet<RealtimeMediaSourceSettings::Flag> flags)
{
    m_currentSettings = std::nullopt;
    if (!flags.containsAny({ RealtimeMediaSourceSettings::Flag::Width, RealtimeMediaSourceSettings::Flag::Height }))
        return;
    if (!m_connected)
        return;
    if (auto* camera = HaikuSharedCamera::existing(persistentID()))
        camera->setSourceSize(*this, requestedSize());
}

IntSize HaikuVideoCaptureSource::requestedSize() const
{
    auto size = this->size();
    if (size.isEmpty())
        size = { 640, 480 };
    return size;
}

void HaikuVideoCaptureSource::connect()
{
    if (m_connected)
        return;
    auto& camera = HaikuSharedCamera::forDevice(persistentID(), name());
    if (!camera.addSource(*this, requestedSize())) {
        HaikuSharedCamera::releaseIfUnused(persistentID());
        captureFailed();
        return;
    }
    m_connected = true;
}

void HaikuVideoCaptureSource::disconnect()
{
    if (!m_connected)
        return;
    m_connected = false;
    if (auto* camera = HaikuSharedCamera::existing(persistentID())) {
        camera->removeSource(*this);
        HaikuSharedCamera::releaseIfUnused(persistentID());
    }
}

void HaikuVideoCaptureSource::startProducingData()
{
    m_lastPicture = { };
    connect();
}

void HaikuVideoCaptureSource::stopProducingData()
{
    disconnect();
}

bool HaikuVideoCaptureSource::wantsPicture(MonotonicTime now)
{
    if (!isProducingData() || muted())
        return false;

    // Keep to the frame rate asked for.
    double rate = frameRate();
    if (rate > 0 && rate < 29 && now - m_lastPicture < Seconds(0.9 / rate))
        return false;
    m_lastPicture = now;
    return true;
}

void HaikuVideoCaptureSource::pictureReceived(VideoFrameHaiku& picture, IntSize fitTo)
{
    if (!fitTo.isEmpty()) {
        if (auto fitted = fitPicture(picture, fitTo))
            dispatchVideoFrameToObservers(*fitted, { });
        return;
    }

    auto size = picture.size();
    if (size != intrinsicSize()) {
        callOnMainThread([weakThis = ThreadSafeWeakPtr { *this }, size] {
            if (RefPtr protectedThis = weakThis.get())
                protectedThis->setIntrinsicSize(size);
        });
    }
    dispatchVideoFrameToObservers(picture, { });
}

// Screen.

CaptureSourceOrError HaikuDisplayCaptureSource::create(const CaptureDevice& device, MediaDeviceHashSalts&& hashSalts, const MediaConstraints* constraints, std::optional<PageIdentifier> pageIdentifier)
{
    auto id = device.persistentId();
    int32_t screenId = B_MAIN_SCREEN_ID.id;
    int32_t windowToken = -1;
    IntSize size;
    if (id.startsWith("haiku-screen:"_s)) {
        screenId = parseInteger<int32_t>(StringView(id).substring(13)).value_or(B_MAIN_SCREEN_ID.id);
        BScreen screen(screen_id { screenId });
        if (!screen.IsValid())
            return CaptureSourceOrError(CaptureSourceError { "The screen is gone"_s, MediaAccessDenialReason::HardwareError });
        BRect frame = screen.Frame();
        size = IntSize(frame.IntegerWidth() + 1, frame.IntegerHeight() + 1);
    } else if (id.startsWith("haiku-window:"_s)) {
        windowToken = parseInteger<int32_t>(StringView(id).substring(13)).value_or(-1);
        client_window_info* info = windowToken >= 0 ? get_window_info(windowToken) : nullptr;
        if (!info)
            return CaptureSourceOrError(CaptureSourceError { "The window is gone"_s, MediaAccessDenialReason::HardwareError });
        size = IntSize(info->window_right - info->window_left + 1, info->window_bottom - info->window_top + 1);
        free(info);
    } else
        return CaptureSourceOrError(CaptureSourceError { "Unknown screen"_s, MediaAccessDenialReason::PermissionDenied });

    auto source = adoptRef(*new HaikuDisplayCaptureSource(device, screenId, windowToken, size, WTF::move(hashSalts), pageIdentifier));
    if (constraints) {
        if (auto error = source->applyConstraints(*constraints))
            return CaptureSourceOrError(CaptureSourceError { error->invalidConstraint });
    }
    return CaptureSourceOrError(WTF::move(source));
}

HaikuDisplayCaptureSource::HaikuDisplayCaptureSource(const CaptureDevice& device, int32_t screenId, int32_t windowToken, IntSize size, MediaDeviceHashSalts&& hashSalts, std::optional<PageIdentifier> pageIdentifier)
    : RealtimeVideoCaptureSource(device, WTF::move(hashSalts), pageIdentifier)
    , m_screenId(screenId)
    , m_windowToken(windowToken)
    , m_screenSize(size)
{
    setIntrinsicSize(size, false);
    setFrameRate(15);
}

HaikuDisplayCaptureSource::~HaikuDisplayCaptureSource()
{
    stopProducingData();
}

void HaikuDisplayCaptureSource::generatePresets()
{
    Vector<VideoPreset> presets;
    presets.append(VideoPreset { { m_screenSize, { { 1, 30 } } } });
    setSupportedPresets(WTF::move(presets));
}

const RealtimeMediaSourceCapabilities& HaikuDisplayCaptureSource::capabilities()
{
    if (!m_capabilities) {
        RealtimeMediaSourceCapabilities capabilities(settings().supportedConstraints());
        capabilities.setDeviceId(hashedId());
        capabilities.setWidth({ 1, m_screenSize.width() });
        capabilities.setHeight({ 1, m_screenSize.height() });
        capabilities.setFrameRate({ 1, 30 });
        m_capabilities = WTF::move(capabilities);
    }
    return *m_capabilities;
}

const RealtimeMediaSourceSettings& HaikuDisplayCaptureSource::settings()
{
    if (!m_currentSettings) {
        RealtimeMediaSourceSettings settings;
        settings.setDeviceId(hashedId());
        settings.setLabel(name());
        settings.setDisplaySurface(m_windowToken >= 0 ? DisplaySurfaceType::Window : DisplaySurfaceType::Monitor);
        settings.setLogicalSurface(false);
        RealtimeMediaSourceSupportedConstraints supportedConstraints;
        supportedConstraints.setSupportsDeviceId(true);
        supportedConstraints.setSupportsWidth(true);
        supportedConstraints.setSupportsHeight(true);
        supportedConstraints.setSupportsAspectRatio(true);
        supportedConstraints.setSupportsFrameRate(true);
        supportedConstraints.setSupportsDisplaySurface(true);
        supportedConstraints.setSupportsLogicalSurface(true);
        settings.setSupportedConstraints(supportedConstraints);
        m_currentSettings = WTF::move(settings);
    }
    m_currentSettings->setWidth(size().width());
    m_currentSettings->setHeight(size().height());
    m_currentSettings->setFrameRate(frameRate());
    return *m_currentSettings;
}

void HaikuDisplayCaptureSource::configurationChanged()
{
    m_currentSettings = std::nullopt;
    m_capabilities = std::nullopt;
    RealtimeMediaSource::configurationChanged();
}

void HaikuDisplayCaptureSource::startProducingData()
{
    {
        Locker locker { m_lock };
        if (m_running)
            return;
        m_running = true;
    }
    m_captureFrameRate = frameRate() > 0 ? frameRate() : 15;
    auto outputSize = size();
    m_outputWidth = outputSize.width();
    m_outputHeight = outputSize.height();
    if (m_windowToken >= 0 && !m_windowMarked) {
        do_window_action(m_windowToken, windowActionCaptureStart, BRect(), false);
        m_windowMarked = true;
    }
    m_thread = Thread::create("Summit screen capture"_s, [protectedThis = Ref { *this }] {
        protectedThis->captureLoop();
    });
}

void HaikuDisplayCaptureSource::stopProducingData()
{
    {
        Locker locker { m_lock };
        if (!m_running)
            return;
        m_running = false;
        m_condition.notifyAll();
    }
    if (m_thread) {
        if (&Thread::currentSingleton() != m_thread.get())
            m_thread->waitForCompletion();
        m_thread = nullptr;
    }
    if (m_windowMarked) {
        do_window_action(m_windowToken, windowActionCaptureStop, BRect(), false);
        m_windowMarked = false;
    }
}

void HaikuDisplayCaptureSource::settingsDidChange(OptionSet<RealtimeMediaSourceSettings::Flag> flags)
{
    m_currentSettings = std::nullopt;
    if (flags.containsAny({ RealtimeMediaSourceSettings::Flag::Width, RealtimeMediaSourceSettings::Flag::Height })) {
        auto outputSize = size();
        m_outputWidth = outputSize.width();
        m_outputHeight = outputSize.height();
    }
    if (flags.contains(RealtimeMediaSourceSettings::Flag::FrameRate) && frameRate() > 0)
        m_captureFrameRate = frameRate();
}

// The largest size of `size`'s shape that fits `box` (no larger than `size`),
// even, as encoders want.
static IntSize fitWithin(IntSize size, IntSize box)
{
    if (box.isEmpty() || (size.width() <= box.width() && size.height() <= box.height()))
        return size;
    double scale = std::min(double(box.width()) / size.width(), double(box.height()) / size.height());
    return { std::max(2, int(size.width() * scale) & ~1), std::max(2, int(size.height() * scale) & ~1) };
}

// Rows read at a time (even, see captureLoop()).
static constexpr int screenBandRows = 128;



void HaikuDisplayCaptureSource::captureLoop()
{
    BScreen screen(screen_id { m_screenId });
    if (!screen.IsValid()) {
        callOnMainThread([protectedThis = Ref { *this }] {
            protectedThis->captureFailed();
        });
        return;
    }

    // A whole band and the last one, kept between pictures.
    std::unique_ptr<BBitmap> bandBitmaps[2];
    // The window drawn whole by app_server (readWindowBitmapFunction()).
    std::unique_ptr<BBitmap> windowBitmap;
    IntSize lastSize = m_screenSize;
    auto next = MonotonicTime::now();
    while (true) {
        {
            Locker locker { m_lock };
            if (!m_running)
                break;
            if (MonotonicTime::now() < next)
                m_condition.waitUntil(m_lock, next);
            if (!m_running)
                break;
        }
        double rate = std::clamp<double>(m_captureFrameRate, 1, 30);
        next = std::max(next + Seconds(1 / rate), MonotonicTime::now());

        if (!isProducingData() || muted())
            continue;

        BRect area = screen.Frame();
        BRect windowFrame;
        if (m_windowToken >= 0) {
            client_window_info* info = get_window_info(m_windowToken);
            if (!info) {
                // The window was closed: so is the track.
                callOnMainThread([protectedThis = Ref { *this }] {
                    protectedThis->captureFailed();
                });
                break;
            }
            bool visible = !info->is_mini && info->show_hide_level <= 0 && (info->workspaces & (1u << current_workspace()));
            windowFrame = BRect(info->window_left, info->window_top, info->window_right, info->window_bottom);
            area = windowFrame & screen.Frame();
            free(info);
            // Hidden or on another workspace: the last picture stays.
            if (!visible || !area.IsValid())
                continue;
        }

        // A window others cover: app_server has it draw its whole content
        // for us. Nothing covers it (drawn is false), or the system cannot:
        // the screen under it is read below.
        RefPtr<VideoFrameHaiku> drawnPicture;
        if (m_windowToken >= 0 && windowFrame.IsValid()) {
            if (auto readWindow = readWindowBitmapFunction()) {
                int drawnWidth = windowFrame.IntegerWidth() + 1;
                int drawnHeight = windowFrame.IntegerHeight() + 1;
                if (!windowBitmap || windowBitmap->Bounds().IntegerWidth() + 1 != drawnWidth || windowBitmap->Bounds().IntegerHeight() + 1 != drawnHeight) {
                    windowBitmap = std::make_unique<BBitmap>(BRect(0, 0, drawnWidth - 1, drawnHeight - 1), B_RGB32);
                    if (windowBitmap->InitCheck() != B_OK)
                        windowBitmap = nullptr;
                }
                bool drawn = false;
                if (windowBitmap && readWindow(m_windowToken, windowBitmap.get(), 300000, &drawn) == B_OK && drawn) {
                    auto picture = VideoFrameHaiku::create(VideoFrameHaiku::Format::I420, { drawnWidth, drawnHeight }, currentMediaTime());
                    auto& y = picture->plane(0);
                    auto& u = picture->plane(1);
                    auto& v = picture->plane(2);
                    if (!libyuv::ARGBToI420(static_cast<const uint8_t*>(windowBitmap->Bits()), windowBitmap->BytesPerRow(),
                        y.data, y.stride, u.data, u.stride, v.data, v.stride, drawnWidth, drawnHeight))
                        drawnPicture = WTF::move(picture);
                }
            }
        }

        const bool drawnByWindow = !!drawnPicture;
        int width = drawnPicture ? drawnPicture->size().width() : area.IntegerWidth() + 1;
        int height = drawnPicture ? drawnPicture->size().height() : area.IntegerHeight() + 1;
        auto picture = drawnPicture ? drawnPicture.releaseNonNull() : VideoFrameHaiku::create(VideoFrameHaiku::Format::I420, { width, height }, currentMediaTime());
        auto& y = picture->plane(0);
        auto& u = picture->plane(1);
        auto& v = picture->plane(2);

        // Reading the screen holds app_server's frame buffer, and every
        // window waits meanwhile: a 3840x1080 desktop drawn at twice that
        // takes a quarter of a second on the X399, whose frame buffer is in
        // video memory (uncached reads). So the picture is read in bands,
        // with a pause after each at least twice as long as the read: the
        // desktop keeps two thirds of app_server's time whatever the rate
        // asked for, and no wait is longer than one band.
        bool complete = true;
        for (int top = 0; top < height && complete && !drawnByWindow; top += screenBandRows) {
            int rows = std::min(screenBandRows, height - top);
            auto& bitmap = bandBitmaps[rows == screenBandRows ? 0 : 1];
            if (!bitmap || bitmap->Bounds().IntegerWidth() + 1 != width || bitmap->Bounds().IntegerHeight() + 1 != rows) {
                bitmap = std::make_unique<BBitmap>(BRect(0, 0, width - 1, rows - 1), B_RGB32);
                if (bitmap->InitCheck() != B_OK) {
                    bitmap = nullptr;
                    complete = false;
                    break;
                }
            }
            BRect band(area.left, area.top + top, area.right, area.top + top + rows - 1);
            auto readStart = MonotonicTime::now();
            if (screen.ReadBitmap(bitmap.get(), true, &band) != B_OK) {
                complete = false;
                break;
            }
            auto readTime = MonotonicTime::now() - readStart;
            // Rows are even except at the bottom, so the chroma rows line up.
            if (libyuv::ARGBToI420(static_cast<const uint8_t*>(bitmap->Bits()), bitmap->BytesPerRow(),
                y.data + top * y.stride, y.stride, u.data + (top / 2) * u.stride, u.stride, v.data + (top / 2) * v.stride, v.stride,
                width, rows)) {
                complete = false;
                break;
            }
            Locker locker { m_lock };
            if (!m_running) {
                complete = false;
                break;
            }
            m_condition.waitFor(m_lock, std::max(readTime * 2, 1_ms));
            if (!m_running)
                complete = false;
        }
        if (!complete)
            continue;
        // The next picture is due one frame after this one started, or now.
        next = std::max(next, MonotonicTime::now());

        IntSize captured(width, height);
        if (captured != lastSize) {
            lastSize = captured;
            callOnMainThread([protectedThis = Ref { *this }, captured] {
                protectedThis->setIntrinsicSize(captured);
            });
        }

        RefPtr<VideoFrameHaiku> output = picture.ptr();
        IntSize outputSize = fitWithin(captured, IntSize(m_outputWidth, m_outputHeight));
        if (outputSize != captured)
            output = picture->resizedTo(outputSize);
        if (output)
            dispatchVideoFrameToObservers(*output, { });
    }
}

// Microphone.

CaptureSourceOrError HaikuAudioCaptureSource::create(const CaptureDevice& device, MediaDeviceHashSalts&& hashSalts, const MediaConstraints* constraints, std::optional<PageIdentifier> pageIdentifier)
{
    auto source = adoptRef(*new HaikuAudioCaptureSource(device, WTF::move(hashSalts), pageIdentifier));
    if (constraints) {
        if (auto error = source->applyConstraints(*constraints))
            return CaptureSourceOrError(CaptureSourceError { error->invalidConstraint });
    }
    return CaptureSourceOrError(WTF::move(source));
}

HaikuAudioCaptureSource::HaikuAudioCaptureSource(const CaptureDevice& device, MediaDeviceHashSalts&& hashSalts, std::optional<PageIdentifier> pageIdentifier)
    : RealtimeMediaSource(device, WTF::move(hashSalts), pageIdentifier)
{
    initializeSampleRate(48000);
    initializeVolume(1);
    // Echo cancellation, noise suppression and gain control (libwebrtc's
    // audio processing) are on unless the page turns them off, as elsewhere.
    initializeEchoCancellation(HaikuVoiceProcessing::isAvailable());
    m_voiceProcessing = echoCancellation();
}

HaikuAudioCaptureSource::~HaikuAudioCaptureSource()
{
    disconnect();
}

const RealtimeMediaSourceCapabilities& HaikuAudioCaptureSource::capabilities()
{
    if (!m_capabilities) {
        RealtimeMediaSourceCapabilities capabilities(settings().supportedConstraints());
        capabilities.setDeviceId(hashedId());
        capabilities.setGroupId(hashedGroupId());
        capabilities.setVolume({ 0.0, 1.0 });
        capabilities.setSampleRate({ 8000, 192000 });
        capabilities.setEchoCancellation(HaikuVoiceProcessing::isAvailable() ? RealtimeMediaSourceCapabilities::EchoCancellation::OnOrOff : RealtimeMediaSourceCapabilities::EchoCancellation::Off);
        m_capabilities = WTF::move(capabilities);
    }
    return *m_capabilities;
}

const RealtimeMediaSourceSettings& HaikuAudioCaptureSource::settings()
{
    if (!m_currentSettings) {
        RealtimeMediaSourceSettings settings;
        settings.setDeviceId(hashedId());
        settings.setGroupId(hashedGroupId());
        settings.setLabel(name());
        RealtimeMediaSourceSupportedConstraints supportedConstraints;
        supportedConstraints.setSupportsDeviceId(true);
        supportedConstraints.setSupportsGroupId(true);
        supportedConstraints.setSupportsEchoCancellation(true);
        supportedConstraints.setSupportsVolume(true);
        supportedConstraints.setSupportsSampleRate(true);
        settings.setSupportedConstraints(supportedConstraints);
        m_currentSettings = WTF::move(settings);
    }
    m_currentSettings->setVolume(volume());
    m_currentSettings->setSampleRate(sampleRate());
    m_currentSettings->setEchoCancellation(echoCancellation());
    return *m_currentSettings;
}

void HaikuAudioCaptureSource::configurationChanged()
{
    m_currentSettings = std::nullopt;
    m_capabilities = std::nullopt;
    RealtimeMediaSource::configurationChanged();
}

void HaikuAudioCaptureSource::settingsDidChange(OptionSet<RealtimeMediaSourceSettings::Flag> flags)
{
    m_currentSettings = std::nullopt;
    if (flags.contains(RealtimeMediaSourceSettings::Flag::Volume))
        m_gain = volume();
    if (flags.contains(RealtimeMediaSourceSettings::Flag::EchoCancellation))
        m_voiceProcessing = echoCancellation() && HaikuVoiceProcessing::isAvailable();
}

void HaikuAudioCaptureSource::startProducingData()
{
    if (m_connected)
        return;
    m_framesSent = 0;
    m_baseTime = MediaTime::invalidTime();
    m_gain = volume();
    auto& microphone = HaikuSharedMicrophone::forDevice(persistentID(), name());
    if (!microphone.addSource(*this)) {
        HaikuSharedMicrophone::releaseIfUnused(persistentID());
        captureFailed();
        return;
    }
    m_connected = true;
    auto rate = microphone.sampleRate();
    if (rate > 0 && rate != sampleRate()) {
        callOnMainThread([weakThis = ThreadSafeWeakPtr { *this }, rate] {
            if (RefPtr protectedThis = weakThis.get())
                protectedThis->setSampleRate(rate);
        });
    }
}

void HaikuAudioCaptureSource::stopProducingData()
{
    disconnect();
}

void HaikuAudioCaptureSource::disconnect()
{
    if (!m_connected)
        return;
    m_connected = false;
    if (auto* microphone = HaikuSharedMicrophone::existing(persistentID())) {
        microphone->removeSource(*this);
        HaikuSharedMicrophone::releaseIfUnused(persistentID());
    }
}

void HaikuAudioCaptureSource::samplesReceived(std::span<const float> samples, unsigned channels, double rate)
{
    if (!isProducingData())
        return;
    float gain = m_gain;
    m_samples.resize(samples.size());
    for (size_t i = 0; i < samples.size(); ++i)
        m_samples[i] = samples[i] * gain;
    sendSamples(m_samples.mutableSpan(), channels, rate);
}

void HaikuAudioCaptureSource::sendSamples(std::span<float> samples, unsigned channels, double rate)
{
    size_t frames = samples.size() / channels;
    if (m_baseTime.isInvalid())
        m_baseTime = currentMediaTime();
    auto time = m_baseTime + MediaTime(m_framesSent * 1000000 / uint64_t(rate), 1000000);
    m_framesSent += frames;

    HaikuAudioData audioData(samples, channels, MonotonicTime::fromRawSeconds(time.toDouble()));
    HaikuAudioStreamDescription description(rate, channels);
    audioSamplesAvailable(time, audioData, description, frames);
}

// System audio.

static constexpr auto systemAudioDeviceId = "haiku-system-audio"_s;
static constexpr const char* mixerMonitorName = "Mixer Monitor";

static bool systemAudioTraceEnabled()
{
    static bool enabled = [] {
        const char* value = getenv("SUMMIT_CAPTURE_TRACE");
        return value && *value && strcmp(value, "0");
    }();
    return enabled;
}

static bool systemAudioCaptureEnabled()
{
    static bool enabled = [] {
        const char* value = getenv("SUMMIT_SYSTEM_AUDIO_CAPTURE");
        return !value || strcmp(value, "0");
    }();
    return enabled;
}

std::optional<CaptureDevice> HaikuSystemAudioCaptureSource::availableDevice()
{
    if (!systemAudioCaptureEnabled())
        return std::nullopt;
    BMediaRoster* roster = BMediaRoster::Roster();
    media_node mixer;
    if (!roster || roster->GetAudioMixer(&mixer) != B_OK)
        return std::nullopt;
    // Asking for the outputs also drops a recorder whose program ended.
    media_output outputs[8];
    int32 count = 0;
    bool hasMonitor = false;
    bool monitorFree = false;
    bool hasSoundCard = false;
    if (roster->GetAllOutputsFor(mixer, outputs, std::size(outputs), &count) == B_OK) {
        for (int32 index = 0; index < count; ++index) {
            bool connected = outputs[index].destination != media_destination::null;
            if (!strcmp(outputs[index].name, mixerMonitorName)) {
                hasMonitor = true;
                port_info info;
                monitorFree = !connected || get_port_info(outputs[index].destination.port, &info) != B_OK;
            } else if (connected)
                hasSoundCard = true;
        }
    }
    roster->ReleaseNode(mixer);
    // Without a sound card the monitor carries nothing (and refuses a
    // connection); another program recording it would refuse ours.
    if (!hasMonitor || !hasSoundCard || !monitorFree)
        return std::nullopt;
    CaptureDevice device(systemAudioDeviceId, CaptureDevice::DeviceType::SystemAudio, "System audio"_s);
    device.setEnabled(true);
    return device;
}

std::optional<CaptureDevice> haikuSystemAudioCaptureDevice()
{
    return HaikuSystemAudioCaptureSource::availableDevice();
}

CaptureSourceOrError HaikuSystemAudioCaptureSource::create(const CaptureDevice& device, MediaDeviceHashSalts&& hashSalts, const MediaConstraints* constraints, std::optional<PageIdentifier> pageIdentifier)
{
    if (!systemAudioCaptureEnabled())
        return CaptureSourceOrError(CaptureSourceError { "System audio capture is off"_s, MediaAccessDenialReason::PermissionDenied });
    auto source = adoptRef(*new HaikuSystemAudioCaptureSource(device, WTF::move(hashSalts), pageIdentifier));
    if (constraints && constraints->isValid) {
        if (auto error = source->applyConstraints(*constraints))
            return CaptureSourceOrError(CaptureSourceError { error->invalidConstraint });
    }
    // Connected now, so a monitor that cannot be recorded fails the request
    // for sound here, before the stream is made (the screen is then shared
    // without it, see RealtimeMediaSourceCenter::createMediaStream()).
    String error;
    if (!source->connect(error))
        return CaptureSourceOrError(CaptureSourceError { WTF::move(error), MediaAccessDenialReason::HardwareError });
    return CaptureSourceOrError(WTF::move(source));
}

HaikuSystemAudioCaptureSource::HaikuSystemAudioCaptureSource(const CaptureDevice& device, MediaDeviceHashSalts&& hashSalts, std::optional<PageIdentifier> pageIdentifier)
    : RealtimeMediaSource(device, WTF::move(hashSalts), pageIdentifier)
{
    initializeSampleRate(48000);
    initializeVolume(1);
    // The computer's sound is not a voice next to a loudspeaker: no echo
    // cancellation, as in Chrome.
    initializeEchoCancellation(false);
}

HaikuSystemAudioCaptureSource::~HaikuSystemAudioCaptureSource()
{
    stopProducingData();
    disconnect();
}

const RealtimeMediaSourceCapabilities& HaikuSystemAudioCaptureSource::capabilities()
{
    if (!m_capabilities) {
        RealtimeMediaSourceCapabilities capabilities(settings().supportedConstraints());
        capabilities.setDeviceId(hashedId());
        capabilities.setVolume({ 0.0, 1.0 });
        capabilities.setSampleRate({ 8000, 192000 });
        capabilities.setEchoCancellation(RealtimeMediaSourceCapabilities::EchoCancellation::Off);
        m_capabilities = WTF::move(capabilities);
    }
    return *m_capabilities;
}

const RealtimeMediaSourceSettings& HaikuSystemAudioCaptureSource::settings()
{
    if (!m_currentSettings) {
        RealtimeMediaSourceSettings settings;
        settings.setDeviceId(hashedId());
        settings.setLabel(name());
        RealtimeMediaSourceSupportedConstraints supportedConstraints;
        supportedConstraints.setSupportsDeviceId(true);
        supportedConstraints.setSupportsEchoCancellation(true);
        supportedConstraints.setSupportsVolume(true);
        supportedConstraints.setSupportsSampleRate(true);
        settings.setSupportedConstraints(supportedConstraints);
        m_currentSettings = WTF::move(settings);
    }
    m_currentSettings->setVolume(volume());
    m_currentSettings->setSampleRate(sampleRate());
    m_currentSettings->setEchoCancellation(false);
    return *m_currentSettings;
}

void HaikuSystemAudioCaptureSource::configurationChanged()
{
    m_currentSettings = std::nullopt;
    m_capabilities = std::nullopt;
    RealtimeMediaSource::configurationChanged();
}

void HaikuSystemAudioCaptureSource::settingsDidChange(OptionSet<RealtimeMediaSourceSettings::Flag> flags)
{
    m_currentSettings = std::nullopt;
    if (flags.contains(RealtimeMediaSourceSettings::Flag::Volume))
        m_gain = volume();
}

bool HaikuSystemAudioCaptureSource::connect(String& error)
{
    ASSERT(isMainThread());
    if (m_connection)
        return true;
    BMediaRoster* roster = BMediaRoster::Roster();
    media_node mixer;
    if (!roster || roster->GetAudioMixer(&mixer) != B_OK) {
        error = "The system mixer is not running"_s;
        return false;
    }
    media_format format;
    format.type = B_MEDIA_RAW_AUDIO;
    format.u.raw_audio = media_raw_audio_format::wildcard;
    status_t status = B_OK;
    // Destroying the connection waits for its handler, so it never outlives
    // this object.
    m_connection = HaikuCaptureConnection::connectToOutput(mixer, mixerMonitorName, "Summit system audio", format, [this](const void* data, size_t bytes, const media_format& format, bigtime_t) {
        buffersReceived(data, bytes, format);
    }, error, status);
    roster->ReleaseNode(mixer);
    if (!m_connection) {
        if (status == B_MEDIA_NOT_CONNECTED)
            error = "There is no sound card"_s;
        else if (status == B_MEDIA_ALREADY_CONNECTED)
            error = "Another program records the computer's sound"_s;
        fprintf(stderr, "Summit: system audio: %s\n", makeUTF8CString(error).legacyCStringPointer());
        return false;
    }
    auto& audio = m_connection->format().u.raw_audio;
    if (audio.frame_rate > 0 && audio.frame_rate != sampleRate())
        setSampleRate(audio.frame_rate);
    return true;
}

void HaikuSystemAudioCaptureSource::disconnect()
{
    m_connection = nullptr;
}

void HaikuSystemAudioCaptureSource::startProducingData()
{
    {
        Locker locker { m_lock };
        if (m_running)
            return;
    }
    // Stopped before (the track was stopped and started again): connect again.
    String error;
    if (!connect(error)) {
        captureFailed();
        return;
    }
    {
        Locker locker { m_sendLock };
        m_baseTime = MediaTime::invalidTime();
        m_framesSent = 0;
        m_rate = 0;
        m_channels = 0;
        m_silenceSince = { };
    }
    m_gain = volume();
    {
        Locker locker { m_lock };
        m_running = true;
    }
    m_silenceThread = Thread::create("Summit system audio"_s, [protectedThis = Ref { *this }] {
        protectedThis->silenceLoop();
    });
}

void HaikuSystemAudioCaptureSource::stopProducingData()
{
    {
        Locker locker { m_lock };
        if (!m_running)
            return;
        m_running = false;
        m_condition.notifyAll();
    }
    if (m_silenceThread) {
        if (&Thread::currentSingleton() != m_silenceThread.get())
            m_silenceThread->waitForCompletion();
        m_silenceThread = nullptr;
    }
    // Frees the monitor for other programs.
    disconnect();
}

static bool convertToFloat(const void* data, size_t bytes, const media_raw_audio_format& audio, Vector<float>& samples)
{
    size_t sampleSize = audio.format & media_raw_audio_format::B_AUDIO_SIZE_MASK;
    if (!sampleSize || !audio.channel_count)
        return false;
    size_t sampleCount = bytes / sampleSize / audio.channel_count * audio.channel_count;
    if (!sampleCount)
        return false;
    samples.resize(sampleCount);
    switch (audio.format) {
    case media_raw_audio_format::B_AUDIO_FLOAT:
        memcpy(samples.mutableSpan().data(), data, sampleCount * sizeof(float));
        return true;
    case media_raw_audio_format::B_AUDIO_INT: {
        auto* in = static_cast<const int32_t*>(data);
        for (size_t i = 0; i < sampleCount; ++i)
            samples[i] = in[i] / 2147483648.0f;
        return true;
    }
    case media_raw_audio_format::B_AUDIO_SHORT: {
        auto* in = static_cast<const int16_t*>(data);
        for (size_t i = 0; i < sampleCount; ++i)
            samples[i] = in[i] / 32768.0f;
        return true;
    }
    case media_raw_audio_format::B_AUDIO_CHAR: {
        auto* in = static_cast<const int8_t*>(data);
        for (size_t i = 0; i < sampleCount; ++i)
            samples[i] = in[i] / 128.0f;
        return true;
    }
    case media_raw_audio_format::B_AUDIO_UCHAR: {
        auto* in = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < sampleCount; ++i)
            samples[i] = (int(in[i]) - 128) / 128.0f;
        return true;
    }
    default:
        return false;
    }
}

void HaikuSystemAudioCaptureSource::buffersReceived(const void* data, size_t bytes, const media_format& format)
{
    if (!isProducingData())
        return;
    // The format the buffer came in: the consumer takes FormatChanged()
    // (another frame rate in Media preferences, another sound card) before
    // the buffers that have it.
    auto& audio = format.u.raw_audio;
    unsigned channels = audio.channel_count;
    double rate = audio.frame_rate;
    if (!channels || rate <= 0)
        return;

    Locker locker { m_sendLock };
    if (!convertToFloat(data, bytes, audio, m_samples))
        return;
    m_lastBuffer = MonotonicTime::now();
    if (m_silenceSince) {
        if (systemAudioTraceEnabled())
            fprintf(stderr, "Summit capture: system audio: the mixer sends again after %.0f ms of silence\n", (m_lastBuffer - m_silenceSince).milliseconds());
        m_silenceSince = { };
    }
    if (muted())
        std::fill(m_samples.begin(), m_samples.end(), 0.0f);
    else if (float gain = m_gain; gain != 1) {
        for (auto& sample : m_samples)
            sample *= gain;
    }
    sendSamples(m_samples.mutableSpan(), channels, rate);
}

void HaikuSystemAudioCaptureSource::sendSamples(std::span<float> samples, unsigned channels, double rate)
{
    size_t frames = samples.size() / channels;
    auto now = MonotonicTime::now();
    if (m_baseTime.isInvalid()) {
        m_baseTime = MediaTime::createWithDouble(now.secondsSinceEpoch().value());
        m_baseClock = now;
        m_framesSent = 0;
    } else if (rate != m_rate) {
        // A new rate goes on from where the last one ended.
        m_baseTime = m_baseTime + MediaTime(m_framesSent * 1000000 / uint64_t(m_rate), 1000000);
        m_baseClock = m_baseClock + Seconds(m_framesSent / m_rate);
        m_framesSent = 0;
    }
    if (rate != m_rate) {
        callOnMainThread([weakThis = ThreadSafeWeakPtr { *this }, rate] {
            if (RefPtr protectedThis = weakThis.get(); protectedThis && protectedThis->sampleRate() != rate)
                protectedThis->setSampleRate(rate);
        });
    }
    m_rate = rate;
    m_channels = channels;

    auto time = m_baseTime + MediaTime(m_framesSent * 1000000 / uint64_t(rate), 1000000);
    m_framesSent += frames;

    HaikuAudioData audioData(samples, channels, MonotonicTime::fromRawSeconds(time.toDouble()));
    HaikuAudioStreamDescription description(rate, channels);
    audioSamplesAvailable(time, audioData, description, frames);
}

// How long the mixer may send nothing before the track carries silence, and
// how far behind the clock silence keeps it: the mixer's buffers come
// ahead of their time by the sound card's latency, and some late.
static constexpr Seconds systemAudioGap = 100_ms;
static constexpr Seconds systemAudioSilenceLag = 20_ms;

void HaikuSystemAudioCaptureSource::silenceLoop()
{
    while (true) {
        {
            Locker locker { m_lock };
            if (!m_running)
                break;
            m_condition.waitFor(m_lock, 10_ms);
            if (!m_running)
                break;
        }
        if (!isProducingData())
            continue;

        Locker locker { m_sendLock };
        auto now = MonotonicTime::now();
        // Nothing was sent yet: the format is that of the connection (the
        // monitor's is the sound card's).
        if (!m_rate) {
            if (!m_connection)
                continue;
            auto& audio = m_connection->format().u.raw_audio;
            if (audio.frame_rate <= 0 || !audio.channel_count)
                continue;
            m_rate = audio.frame_rate;
            m_channels = audio.channel_count;
            m_lastBuffer = now - systemAudioGap;
        }
        if (now - m_lastBuffer < systemAudioGap)
            continue;
        if (m_baseTime.isInvalid()) {
            m_baseTime = MediaTime::createWithDouble(now.secondsSinceEpoch().value());
            m_baseClock = now;
            m_framesSent = 0;
        }
        double due = ((now - m_baseClock) - systemAudioSilenceLag).seconds() * m_rate;
        if (due <= double(m_framesSent))
            continue;
        if (!m_silenceSince) {
            m_silenceSince = now;
            if (systemAudioTraceEnabled())
                fprintf(stderr, "Summit capture: system audio: the mixer sends nothing; silence from frame %llu\n", static_cast<unsigned long long>(m_framesSent));
        }
        // Long gaps go out in pieces of 10 ms, as audio does.
        size_t chunk = std::max<size_t>(1, size_t(m_rate / 100));
        size_t frames = std::min<size_t>(size_t(due - m_framesSent), chunk * 50);
        while (frames) {
            size_t count = std::min(frames, chunk);
            m_silence.fill(0, count * m_channels);
            sendSamples(m_silence.mutableSpan(), m_channels, m_rate);
            frames -= count;
        }
    }
}

// A recording in place of the microphone, for speech recognition tests.

static constexpr auto speechTestDeviceId = "haiku-speech-test-recording"_s;

struct HaikuSpeechTestAudioSource::Recording {
    WTF_DEPRECATED_MAKE_STRUCT_FAST_ALLOCATED(Recording);
    Vector<uint8_t> file;
    SpeechWavInfo info;
};

static String speechTestRecordingPath()
{
    const char* path = getenv("SUMMIT_RECOGNITION_WAV");
    return path && *path ? String::fromUTF8(path) : String();
}

std::optional<CaptureDevice> HaikuSpeechTestAudioSource::device()
{
    if (speechTestRecordingPath().isEmpty())
        return std::nullopt;
    CaptureDevice device(speechTestDeviceId, CaptureDevice::DeviceType::Microphone, "Speech recognition test recording"_s);
    device.setEnabled(true);
    device.setIsDefault(true);
    return device;
}

bool HaikuSpeechTestAudioSource::isTestDevice(const CaptureDevice& device)
{
    return device.persistentId() == speechTestDeviceId;
}

CaptureSourceOrError HaikuSpeechTestAudioSource::create(const CaptureDevice& device, MediaDeviceHashSalts&& hashSalts, std::optional<PageIdentifier> pageIdentifier)
{
    auto path = speechTestRecordingPath();
    auto recording = makeUnique<Recording>();
    const char* problem = nullptr;
    if (auto file = FileSystem::readEntireFile(path)) {
        recording->file = WTF::move(*file);
        speechParseWav(recording->file.span().data(), recording->file.size(), recording->info, problem);
    } else
        problem = "the file cannot be read";
    if (problem) {
        fprintf(stderr, "Summit speech recognition: SUMMIT_RECOGNITION_WAV=%s: %s\n", makeUTF8CString(path).legacyCStringPointer(), problem);
        return CaptureSourceOrError(CaptureSourceError { makeString("The test recording cannot be used: "_s, String::fromUTF8(problem)), MediaAccessDenialReason::HardwareError });
    }
    fprintf(stderr, "Summit speech recognition: the microphone is the recording %s (%.1f s, %u Hz, %u channels)\n", makeUTF8CString(path).legacyCStringPointer(),
        double(recording->info.frameCount()) / recording->info.sampleRate, unsigned(recording->info.sampleRate), unsigned(recording->info.channels));
    return CaptureSourceOrError(adoptRef(*new HaikuSpeechTestAudioSource(device, WTF::move(hashSalts), pageIdentifier, WTF::move(recording))));
}

HaikuSpeechTestAudioSource::HaikuSpeechTestAudioSource(const CaptureDevice& device, MediaDeviceHashSalts&& hashSalts, std::optional<PageIdentifier> pageIdentifier, std::unique_ptr<Recording>&& recording)
    : RealtimeMediaSource(device, WTF::move(hashSalts), pageIdentifier)
    , m_recording(WTF::move(recording))
{
    initializeSampleRate(m_recording->info.sampleRate);
    initializeVolume(1);
    initializeEchoCancellation(false);
}

HaikuSpeechTestAudioSource::~HaikuSpeechTestAudioSource()
{
    stopProducingData();
}

const RealtimeMediaSourceCapabilities& HaikuSpeechTestAudioSource::capabilities()
{
    if (!m_capabilities) {
        RealtimeMediaSourceCapabilities capabilities(settings().supportedConstraints());
        capabilities.setDeviceId(hashedId());
        capabilities.setVolume({ 1.0, 1.0 });
        capabilities.setSampleRate({ static_cast<int>(m_recording->info.sampleRate), static_cast<int>(m_recording->info.sampleRate) });
        capabilities.setEchoCancellation(RealtimeMediaSourceCapabilities::EchoCancellation::Off);
        m_capabilities = WTF::move(capabilities);
    }
    return *m_capabilities;
}

const RealtimeMediaSourceSettings& HaikuSpeechTestAudioSource::settings()
{
    if (!m_currentSettings) {
        RealtimeMediaSourceSettings settings;
        settings.setDeviceId(hashedId());
        settings.setLabel(name());
        RealtimeMediaSourceSupportedConstraints supportedConstraints;
        supportedConstraints.setSupportsDeviceId(true);
        supportedConstraints.setSupportsSampleRate(true);
        settings.setSupportedConstraints(supportedConstraints);
        settings.setVolume(1);
        settings.setSampleRate(m_recording->info.sampleRate);
        settings.setEchoCancellation(false);
        m_currentSettings = WTF::move(settings);
    }
    return *m_currentSettings;
}

void HaikuSpeechTestAudioSource::startProducingData()
{
    {
        Locker locker { m_lock };
        if (m_running)
            return;
        m_running = true;
    }
    m_thread = Thread::create("Summit speech test recording"_s, [protectedThis = Ref { *this }] {
        protectedThis->playLoop();
    });
}

void HaikuSpeechTestAudioSource::stopProducingData()
{
    {
        Locker locker { m_lock };
        if (!m_running)
            return;
        m_running = false;
        m_condition.notifyAll();
    }
    if (m_thread) {
        if (&Thread::currentSingleton() != m_thread.get())
            m_thread->waitForCompletion();
        m_thread = nullptr;
    }
}

void HaikuSpeechTestAudioSource::playLoop()
{
    auto& info = m_recording->info;
    const uint8_t* file = m_recording->file.span().data();
    double rate = info.sampleRate;
    unsigned channels = info.channels;
    // 10 ms at a time, as a microphone's buffers come.
    size_t chunk = std::max<size_t>(1, info.sampleRate / 100);
    std::vector<float> converted;
    Vector<float> samples;
    auto baseClock = MonotonicTime::now();
    auto baseTime = MediaTime::createWithDouble(baseClock.secondsSinceEpoch().value());
    uint64_t framesSent = 0;
    bool announcedEnd = false;

    while (true) {
        {
            Locker locker { m_lock };
            if (!m_running)
                break;
            m_condition.waitFor(m_lock, 10_ms);
            if (!m_running)
                break;
        }
        // What is due by the clock, at most half a second at once after a
        // stall.
        double due = (MonotonicTime::now() - baseClock).seconds() * rate;
        for (unsigned sent = 0; framesSent + chunk <= due && sent < 50; ++sent) {
            size_t frames = speechConvertWavFrames(file, info, framesSent, chunk, converted);
            samples.fill(0, chunk * channels);
            if (frames)
                memcpy(samples.mutableSpan().data(), converted.data(), frames * channels * sizeof(float));
            else if (!announcedEnd) {
                // After the recording: silence, which is what ends an
                // utterance.
                announcedEnd = true;
                fprintf(stderr, "Summit speech recognition: the test recording is over; silence follows\n");
            }
            auto time = baseTime + MediaTime(framesSent * 1000000 / uint64_t(rate), 1000000);
            framesSent += chunk;
            HaikuAudioData audioData(samples.span(), channels, MonotonicTime::fromRawSeconds(time.toDouble()));
            HaikuAudioStreamDescription description(rate, channels);
            audioSamplesAvailable(time, audioData, description, chunk);
        }
    }
}

// The center's platform factories.

AudioCaptureFactory& RealtimeMediaSourceCenter::defaultAudioCaptureFactory()
{
    return HaikuAudioCaptureFactory::singleton();
}

VideoCaptureFactory& RealtimeMediaSourceCenter::defaultVideoCaptureFactory()
{
    return HaikuVideoCaptureFactory::singleton();
}

DisplayCaptureFactory& RealtimeMediaSourceCenter::defaultDisplayCaptureFactory()
{
    return HaikuDisplayCaptureFactory::singleton();
}

} // namespace WebCore

#endif // ENABLE(MEDIA_STREAM) && PLATFORM(HAIKU)
