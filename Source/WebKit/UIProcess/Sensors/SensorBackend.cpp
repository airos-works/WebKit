/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "SensorBackend.h"

#if ENABLE(GENERIC_SENSORS)

#include <wtf/MainThread.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/TZoneMallocInlines.h>

namespace WebKit {
using namespace WebCore;

WTF_MAKE_TZONE_ALLOCATED_IMPL(SensorBackend);

// How quickly the gravity made from the accelerometer follows it: a low-pass
// filter with this time constant (as Chromium's).
static constexpr Seconds gravityTimeConstant = 200_ms;

static size_t index(SensorType type)
{
    return static_cast<size_t>(type);
}

SensorBackend& SensorBackend::singleton()
{
    ASSERT(isMainThread());
    static NeverDestroyed<std::unique_ptr<SensorBackend>> backend = create();
    return *backend.get();
}

SensorBackend::SensorBackend() = default;
SensorBackend::~SensorBackend() = default;

#if !PLATFORM(HAIKU) && !OS(ANDROID)
namespace {
// Ports that read no sensors: everything fails, and pages see no sensor.
class NullSensorBackend final : public SensorBackend {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(NullSensorBackend);
    bool platformHasSensor(SensorType) const final { return false; }
    bool platformStart(SensorType, double) final { return false; }
    void platformStop(SensorType) final { }
};
}

std::unique_ptr<SensorBackend> SensorBackend::create()
{
    return makeUnique<NullSensorBackend>();
}
#endif

bool SensorBackend::isMadeFromAccelerometer(SensorType type) const
{
    return (type == SensorType::Gravity || type == SensorType::LinearAcceleration) && !platformHasSensor(type);
}

void SensorBackend::addClient(SensorType type, SensorBackendClient& client, double frequency)
{
    m_clients[index(type)].set(client, frequency);
    updatePlatform();
}

void SensorBackend::removeClient(SensorType type, SensorBackendClient& client)
{
    if (m_clients[index(type)].remove(client))
        updatePlatform();
}

void SensorBackend::removeClient(SensorBackendClient& client)
{
    bool removed = false;
    for (auto& clients : m_clients)
        removed |= clients.remove(client);
    if (removed)
        updatePlatform();
}

void SensorBackend::updatePlatform()
{
    std::array<double, sensorTypeCount> wanted { };
    for (size_t i = 0; i < sensorTypeCount; ++i) {
        auto type = static_cast<SensorType>(i);
        double frequency = 0;
        for (auto client : m_clients[i])
            frequency = std::max(frequency, client.value);
        frequency = std::min(frequency, maximumSensorFrequency);
        auto hardware = isMadeFromAccelerometer(type) ? SensorType::Accelerometer : type;
        wanted[index(hardware)] = std::max(wanted[index(hardware)], frequency);
    }

    for (size_t i = 0; i < sensorTypeCount; ++i) {
        auto type = static_cast<SensorType>(i);
        if (wanted[i] == m_platformFrequency[i])
            continue;
        if (!wanted[i]) {
            m_platformFrequency[i] = 0;
            if (type == SensorType::Accelerometer)
                m_gravity = std::nullopt;
            platformStop(type);
            continue;
        }
        if (!platformHasSensor(type) || !platformStart(type, wanted[i])) {
            m_platformFrequency[i] = 0;
            fail(type);
            continue;
        }
        m_platformFrequency[i] = wanted[i];
    }
}

void SensorBackend::didReceivePlatformReading(SensorType type, const SensorReading& reading)
{
    ASSERT(isMainThread());
    if (!m_platformFrequency[index(type)])
        return;
    deliver(type, reading);
    if (type != SensorType::Accelerometer)
        return;

    bool wantsGravity = isMadeFromAccelerometer(SensorType::Gravity) && !m_clients[index(SensorType::Gravity)].isEmptyIgnoringNullReferences();
    bool wantsLinear = isMadeFromAccelerometer(SensorType::LinearAcceleration) && !m_clients[index(SensorType::LinearAcceleration)].isEmptyIgnoringNullReferences();
    if (!wantsGravity && !wantsLinear) {
        m_gravity = std::nullopt;
        return;
    }

    if (!m_gravity)
        m_gravity = reading;
    else {
        double elapsed = std::max(0.0, (reading.timestamp - m_gravity->timestamp).seconds());
        double alpha = elapsed / (gravityTimeConstant.seconds() + elapsed);
        for (size_t i = 0; i < 3; ++i)
            m_gravity->values[i] += alpha * (reading.values[i] - m_gravity->values[i]);
        m_gravity->timestamp = reading.timestamp;
    }

    if (wantsGravity)
        deliver(SensorType::Gravity, *m_gravity);
    if (wantsLinear) {
        SensorReading linear { reading.timestamp, { } };
        for (size_t i = 0; i < 3; ++i)
            linear.values[i] = reading.values[i] - m_gravity->values[i];
        deliver(SensorType::LinearAcceleration, linear);
    }
}

void SensorBackend::didFailPlatform(SensorType type)
{
    ASSERT(isMainThread());
    if (!m_platformFrequency[index(type)])
        return;
    m_platformFrequency[index(type)] = 0;
    if (type == SensorType::Accelerometer)
        m_gravity = std::nullopt;
    fail(type);
}

void SensorBackend::deliver(SensorType type, const SensorReading& reading)
{
    Vector<WeakPtr<SensorBackendClient>> clients;
    for (auto client : m_clients[index(type)])
        clients.append(client.key);
    for (auto& client : clients) {
        if (client)
            client->sensorReadingChanged(type, reading);
    }
}

// The hardware sensor is not there or stopped: its clients, and those of the
// sensors made from it, are told and let go.
void SensorBackend::fail(SensorType hardware)
{
    Vector<std::pair<SensorType, WeakPtr<SensorBackendClient>>> failed;
    for (size_t i = 0; i < sensorTypeCount; ++i) {
        auto type = static_cast<SensorType>(i);
        if (type != hardware && !(hardware == SensorType::Accelerometer && isMadeFromAccelerometer(type)))
            continue;
        for (auto client : m_clients[i])
            failed.append({ type, client.key });
        m_clients[i].clear();
    }
    for (auto& [type, client] : failed) {
        if (client)
            client->sensorFailed(type);
    }
}

} // namespace WebKit

#endif // ENABLE(GENERIC_SENSORS)
