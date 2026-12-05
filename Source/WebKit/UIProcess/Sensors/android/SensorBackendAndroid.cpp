/*
 * Copyright (C) 2026 air/OS Works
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
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "SensorBackend.h"

#if ENABLE(GENERIC_SENSORS) && OS(ANDROID)

#include <android/looper.h>
#include <android/sensor.h>
#include <cmath>
#include <wtf/Condition.h>
#include <wtf/Lock.h>
#include <wtf/RunLoop.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/Threading.h>
#include <wtf/Vector.h>

namespace WebKit {
using namespace WebCore;

namespace {

// The Android sensor each of Summit's sensor types reads. Android's device
// coordinates and units are those of the Generic Sensor specifications (x to
// the right of the screen in its natural orientation, y to its top, z out of
// it; m/s² with gravity in the accelerometer, rad/s, µT, lux), and its
// rotation vectors are quaternions against east-north-up (absolute) or an
// arbitrary start (game rotation vector: relative).
int androidSensorType(SensorType type)
{
    switch (type) {
    case SensorType::Accelerometer: return ASENSOR_TYPE_ACCELEROMETER;
    case SensorType::LinearAcceleration: return ASENSOR_TYPE_LINEAR_ACCELERATION;
    case SensorType::Gravity: return ASENSOR_TYPE_GRAVITY;
    case SensorType::Gyroscope: return ASENSOR_TYPE_GYROSCOPE;
    case SensorType::Magnetometer: return ASENSOR_TYPE_MAGNETIC_FIELD;
    case SensorType::AbsoluteOrientation: return ASENSOR_TYPE_ROTATION_VECTOR;
    case SensorType::RelativeOrientation: return ASENSOR_TYPE_GAME_ROTATION_VECTOR;
    case SensorType::AmbientLight: return ASENSOR_TYPE_LIGHT;
    }
    return -1;
}

std::optional<SensorType> sensorTypeForAndroid(int type)
{
    for (uint8_t i = 0; i < sensorTypeCount; ++i) {
        if (androidSensorType(static_cast<SensorType>(i)) == type)
            return static_cast<SensorType>(i);
    }
    return std::nullopt;
}

// The sensors run on a thread of their own with an ALooper (the UI process's
// main thread is a GLib loop, not Android's); readings go to the main thread.
// The main thread asks for changes through m_wanted and wakes the looper,
// which registers and unregisters sensors there (event queues are not to be
// used from two threads).
class SensorBackendAndroid final : public SensorBackend {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(SensorBackendAndroid);
public:
    SensorBackendAndroid()
    {
        m_manager = ASensorManager_getInstanceForPackage(nullptr);
    }

private:
    bool platformHasSensor(SensorType type) const final
    {
        return m_manager && ASensorManager_getDefaultSensor(m_manager, androidSensorType(type));
    }

    bool platformStart(SensorType, double frequency) final;
    void platformStop(SensorType) final;

    void ensureThread();
    void run();
    void applyWanted(ASensorEventQueue*, std::array<double, sensorTypeCount>& registered);

    ASensorManager* m_manager { nullptr };

    Lock m_lock;
    Condition m_condition;
    // Per sensor type: the frequency wanted, 0 for off.
    std::array<double, sensorTypeCount> m_wanted WTF_GUARDED_BY_LOCK(m_lock) { };
    ALooper* m_looper WTF_GUARDED_BY_LOCK(m_lock) { nullptr };
    bool m_threadReady WTF_GUARDED_BY_LOCK(m_lock) { false };

    // Main thread.
    RefPtr<Thread> m_thread;
};

bool SensorBackendAndroid::platformStart(SensorType type, double frequency)
{
    if (!platformHasSensor(type) || frequency <= 0)
        return false;
    ensureThread();
    Locker locker { m_lock };
    m_wanted[static_cast<size_t>(type)] = frequency;
    if (m_looper)
        ALooper_wake(m_looper);
    return true;
}

void SensorBackendAndroid::platformStop(SensorType type)
{
    Locker locker { m_lock };
    m_wanted[static_cast<size_t>(type)] = 0;
    if (m_looper)
        ALooper_wake(m_looper);
}

// The thread stays once started (it sleeps in the looper while no sensor is
// on): stopping it would only make the next start slower.
void SensorBackendAndroid::ensureThread()
{
    if (m_thread)
        return;
    m_thread = Thread::create("Sensors"_s, [this] {
        run();
    });
    Locker locker { m_lock };
    m_condition.wait(m_lock, [this] {
        assertIsHeld(m_lock);
        return m_threadReady;
    });
}

void SensorBackendAndroid::applyWanted(ASensorEventQueue* queue, std::array<double, sensorTypeCount>& registered)
{
    std::array<double, sensorTypeCount> wanted;
    {
        Locker locker { m_lock };
        wanted = m_wanted;
    }
    for (size_t i = 0; i < sensorTypeCount; ++i) {
        if (wanted[i] == registered[i])
            continue;
        auto type = static_cast<SensorType>(i);
        const ASensor* sensor = ASensorManager_getDefaultSensor(m_manager, androidSensorType(type));
        if (!sensor)
            continue;
        if (registered[i])
            ASensorEventQueue_disableSensor(queue, sensor);
        registered[i] = 0;
        if (!wanted[i])
            continue;
        // No batching: a page wants readings as they come.
        int32_t periodMicroseconds = std::max<int32_t>(std::lround(1000000 / wanted[i]), ASensor_getMinDelay(sensor));
        if (ASensorEventQueue_registerSensor(queue, sensor, periodMicroseconds, 0) < 0) {
            RunLoop::mainSingleton().dispatch([this, type] {
                didFailPlatform(type);
            });
            continue;
        }
        registered[i] = wanted[i];
    }
}

void SensorBackendAndroid::run()
{
    // Non-callback mode: the queue's events come back from ALooper_pollOnce()
    // under its identifier (without it the queue is never polled).
    ALooper* looper = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
    ASensorEventQueue* queue = ASensorManager_createEventQueue(m_manager, looper, 1, nullptr, nullptr);
    {
        Locker locker { m_lock };
        m_looper = looper;
        m_threadReady = true;
        m_condition.notifyAll();
    }
    std::array<double, sensorTypeCount> registered { };
    for (;;) {
        applyWanted(queue, registered);
        int identifier = ALooper_pollOnce(-1, nullptr, nullptr, nullptr);
        if (identifier != 1)
            continue; // Woken to change what runs.
        ASensorEvent events[16];
        ssize_t count;
        while ((count = ASensorEventQueue_getEvents(queue, events, std::size(events))) > 0) {
            for (ssize_t i = 0; i < count; ++i) {
                auto& event = events[i];
                auto type = sensorTypeForAndroid(event.type);
                if (!type)
                    continue;
                SensorReading reading { MonotonicTime::now(), { event.data[0], event.data[1], event.data[2], 0 } };
                if (*type == SensorType::AbsoluteOrientation || *type == SensorType::RelativeOrientation) {
                    // The rotation vector's w may be left out (data[3] 0 on
                    // old drivers): the quaternion is a unit one.
                    double w = event.data[3];
                    if (!w) {
                        double rest = 1 - event.data[0] * event.data[0] - event.data[1] * event.data[1] - event.data[2] * event.data[2];
                        w = rest > 0 ? std::sqrt(rest) : 0;
                    }
                    reading.values[3] = w;
                }
                RunLoop::mainSingleton().dispatch([this, type = *type, reading] {
                    didReceivePlatformReading(type, reading);
                });
            }
        }
    }
}

} // namespace

std::unique_ptr<SensorBackend> SensorBackend::create()
{
    return makeUnique<SensorBackendAndroid>();
}

} // namespace WebKit

#endif // ENABLE(GENERIC_SENSORS) && OS(ANDROID)
