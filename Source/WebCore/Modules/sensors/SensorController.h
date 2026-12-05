/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS)

#include <WebCore/SensorClient.h>
#include <WebCore/SensorType.h>
#include <WebCore/Supplementable.h>
#include <wtf/AbstractRefCounted.h>
#include <wtf/CheckedPtr.h>
#include <wtf/Ref.h>
#include <wtf/TZoneMalloc.h>
#include <wtf/WeakHashMap.h>
#include <wtf/WeakPtr.h>

namespace WebCore {

class Page;
class SensorDeviceMotionClient;
class SensorDeviceOrientationClient;

class SensorObserver : public CanMakeWeakPtr<SensorObserver>, public AbstractRefCounted {
public:
    virtual ~SensorObserver() = default;
    virtual void sensorReadingChanged(SensorType, const SensorReading&) = 0;
    virtual void sensorFailed(SensorType) = 0;
};

// A page's platform sensors: starts each one while something observes it, at
// the highest frequency asked for, and hands its readings to the observers
// (Sensor objects of the Generic Sensor API, and the clients behind
// DeviceMotionEvent and DeviceOrientationEvent).
class SensorController final : public Supplement<Page>, public CanMakeCheckedPtr<SensorController> {
    WTF_MAKE_TZONE_ALLOCATED(SensorController);
    WTF_OVERRIDE_DELETE_FOR_CHECKED_PTR(SensorController);
public:
    explicit SensorController(Page&, Ref<SensorClient>&&);
    ~SensorController();

    // Gives the page sensors, and the device motion and orientation events
    // made from them.
    WEBCORE_EXPORT static void provideTo(Page&, Ref<SensorClient>&&);
    WEBCORE_EXPORT static SensorController* from(Page*);

    void addObserver(SensorType, SensorObserver&, double frequency);
    void removeObserver(SensorType, SensorObserver&);
    bool NODELETE isRunning(SensorType) const;
    const std::optional<SensorReading>& NODELETE lastReading(SensorType) const;

    WEBCORE_EXPORT void didReceiveReading(SensorType, const SensorReading&);
    WEBCORE_EXPORT void didFail(SensorType);

private:
    static ASCIILiteral supplementName() { return "SensorController"_s; }
    void updateFrequency(SensorType);

    struct Entry {
        WeakHashMap<SensorObserver, double> observers;
        double frequency { 0 };
        std::optional<SensorReading> lastReading;
    };
    Entry& entry(SensorType type) { return m_entries[static_cast<size_t>(type)]; }
    const Entry& entry(SensorType type) const { return m_entries[static_cast<size_t>(type)]; }

    const Ref<SensorClient> m_client;
#if USE(SUMMIT)
    WeakPtr<Page> m_page;
#endif
    std::array<Entry, sensorTypeCount> m_entries;
#if ENABLE(DEVICE_ORIENTATION) && !PLATFORM(IOS_FAMILY)
    RefPtr<SensorDeviceMotionClient> m_deviceMotionClient;
    RefPtr<SensorDeviceOrientationClient> m_deviceOrientationClient;
#endif
};

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS)
