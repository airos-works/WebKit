/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS)

#include <WebCore/SensorType.h>
#include <array>
#include <wtf/AbstractRefCounted.h>
#include <wtf/CheckedPtr.h>
#include <wtf/TZoneMalloc.h>
#include <wtf/WeakHashMap.h>
#include <wtf/WeakPtr.h>

namespace WebKit {

class SensorBackendClient : public CanMakeWeakPtr<SensorBackendClient>, public AbstractRefCounted {
public:
    virtual ~SensorBackendClient() = default;
    virtual void sensorReadingChanged(WebCore::SensorType, const WebCore::SensorReading&) = 0;
    virtual void sensorFailed(WebCore::SensorType) = 0;
};

// The device's sensors, shared by every page (each page's
// WebSensorProviderProxy is a client): runs each hardware sensor while a
// client wants it, at the highest frequency asked for. Gravity and linear
// acceleration are made from the accelerometer where the platform has no
// sensor of its own for them (as Chromium's fusion of the accelerometer
// alone). Main thread only; the platform hands its readings over there.
class SensorBackend {
    WTF_MAKE_TZONE_ALLOCATED(SensorBackend);
public:
    static SensorBackend& singleton();
    virtual ~SensorBackend();

    void addClient(WebCore::SensorType, SensorBackendClient&, double frequency);
    void removeClient(WebCore::SensorType, SensorBackendClient&);
    void removeClient(SensorBackendClient&);

protected:
    SensorBackend();

    // Whether the platform reads this sensor itself (and doesn't need it made
    // from others).
    virtual bool platformHasSensor(WebCore::SensorType) const = 0;
    // Starts a sensor, or changes its frequency. False: the device has none.
    virtual bool platformStart(WebCore::SensorType, double frequency) = 0;
    virtual void platformStop(WebCore::SensorType) = 0;

    void didReceivePlatformReading(WebCore::SensorType, const WebCore::SensorReading&);
    void didFailPlatform(WebCore::SensorType);

private:
    static std::unique_ptr<SensorBackend> create();

    bool isMadeFromAccelerometer(WebCore::SensorType) const;
    void updatePlatform();
    void deliver(WebCore::SensorType, const WebCore::SensorReading&);
    void fail(WebCore::SensorType);

    using Clients = WeakHashMap<SensorBackendClient, double>;
    std::array<Clients, WebCore::sensorTypeCount> m_clients;
    std::array<double, WebCore::sensorTypeCount> m_platformFrequency { };
    std::optional<WebCore::SensorReading> m_gravity;
};

} // namespace WebKit

#endif // ENABLE(GENERIC_SENSORS)
