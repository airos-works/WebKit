/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "SensorBackend.h"

#if ENABLE(GENERIC_SENSORS) && PLATFORM(HAIKU)

#include <Drivers.h>
#include <OS.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <wtf/Condition.h>
#include <wtf/Lock.h>
#include <wtf/RunLoop.h>
#include <wtf/Threading.h>

namespace WebKit {
using namespace WebCore;

namespace {

// From air/OS's <drivers/accelerometer.h> (the bosch_accel driver of 2-in-1
// laptops, November 2026), copied: the SDKs Summit builds against may be
// older than the header, and ACCELEROMETER_API_VERSION fixes the ioctls.
// Readings are in mg along the axes of the part of the machine the sensor
// sits in (x right, y to the top, z out of the screen), so the one behind the
// screen reads in the device coordinate system of the sensor specifications.
constexpr auto accelerometerDirectory = "/dev/sensor/accelerometer";
enum : uint32 {
    ACCELEROMETER_GET_INFO = B_DEVICE_OP_CODES_END + 0x4100,
    ACCELEROMETER_GET_SAMPLE,
};
enum : uint32 {
    ACCELEROMETER_LOCATION_UNKNOWN = 0,
    ACCELEROMETER_LOCATION_DISPLAY,
    ACCELEROMETER_LOCATION_BASE,
};
struct accelerometer_info {
    uint32 version;
    uint32 location;
    char name[32];
    int32 range;
    int32 resolution;
};
struct accelerometer_sample {
    bigtime_t time;
    int32 x;
    int32 y;
    int32 z;
    uint32 _reserved;
};

constexpr double standardGravity = 9.80665; // m/s² in 1 g

// The accelerometer: polled on a thread of its own, readings handed to the
// main thread. SUMMIT_SENSOR_ACCELEROMETER=<file> reads "x y z" (mg) from a
// text file instead, read again each time, to test without the hardware (as
// tablet_server's --display-accelerometer).
class SensorBackendHaiku final : public SensorBackend {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(SensorBackendHaiku);
public:
    SensorBackendHaiku() = default;

private:
    bool platformHasSensor(SensorType type) const final { return type == SensorType::Accelerometer; }
    bool platformStart(SensorType, double frequency) final;
    void platformStop(SensorType) final;

    static int openAccelerometer();
    void run(int fd, unsigned generation);
    void joinThread();

    Lock m_lock;
    Condition m_condition;
    double m_frequency { 0 };
    bool m_stopping { false };

    // Main thread.
    RefPtr<Thread> m_thread;
    unsigned m_generation { 0 };
};

int SensorBackendHaiku::openAccelerometer()
{
    if (const char* file = getenv("SUMMIT_SENSOR_ACCELEROMETER"); file && *file)
        return open(file, O_RDONLY);

    DIR* directory = opendir(accelerometerDirectory);
    if (!directory)
        return -1;
    // The sensor behind the screen; any other one if there is none.
    int chosen = -1;
    while (struct dirent* entry = readdir(directory)) {
        if (entry->d_name[0] == '.')
            continue;
        char path[B_PATH_NAME_LENGTH];
        snprintf(path, sizeof(path), "%s/%s", accelerometerDirectory, entry->d_name);
        int fd = open(path, O_RDONLY);
        if (fd < 0)
            continue;
        accelerometer_info info { };
        if (ioctl(fd, ACCELEROMETER_GET_INFO, &info, sizeof(info)) != 0) {
            close(fd);
            continue;
        }
        if (info.location == ACCELEROMETER_LOCATION_DISPLAY) {
            if (chosen >= 0)
                close(chosen);
            chosen = fd;
            break;
        }
        if (chosen < 0)
            chosen = fd;
        else
            close(fd);
    }
    closedir(directory);
    return chosen;
}

static bool readSample(int fd, bool fromFile, accelerometer_sample& sample)
{
    if (!fromFile)
        return ioctl(fd, ACCELEROMETER_GET_SAMPLE, &sample, sizeof(sample)) == 0;
    char text[96] { };
    ssize_t length = pread(fd, text, sizeof(text) - 1, 0);
    if (length <= 0)
        return false;
    int x, y, z;
    if (sscanf(text, "%d %d %d", &x, &y, &z) != 3)
        return false;
    sample.x = x;
    sample.y = y;
    sample.z = z;
    return true;
}

bool SensorBackendHaiku::platformStart(SensorType type, double frequency)
{
    if (type != SensorType::Accelerometer)
        return false;
    if (m_thread) {
        Locker locker { m_lock };
        m_frequency = frequency;
        m_condition.notifyAll();
        return true;
    }

    int fd = openAccelerometer();
    if (fd < 0)
        return false;
    {
        Locker locker { m_lock };
        m_frequency = frequency;
        m_stopping = false;
    }
    unsigned generation = ++m_generation;
    m_thread = Thread::create("Accelerometer"_s, [this, fd, generation] {
        run(fd, generation);
    });
    return true;
}

void SensorBackendHaiku::platformStop(SensorType type)
{
    if (type == SensorType::Accelerometer)
        joinThread();
}

void SensorBackendHaiku::joinThread()
{
    if (!m_thread)
        return;
    {
        Locker locker { m_lock };
        m_stopping = true;
        m_condition.notifyAll();
    }
    m_thread->waitForCompletion();
    m_thread = nullptr;
    ++m_generation;
}

void SensorBackendHaiku::run(int fd, unsigned generation)
{
    bool fromFile = getenv("SUMMIT_SENSOR_ACCELEROMETER") && *getenv("SUMMIT_SENSOR_ACCELEROMETER");
    for (;;) {
        accelerometer_sample sample { };
        if (!readSample(fd, fromFile, sample)) {
            // The sensor went away: whoever wants it again opens it again.
            RunLoop::mainSingleton().dispatch([this, generation] {
                if (generation != m_generation)
                    return;
                joinThread();
                didFailPlatform(SensorType::Accelerometer);
            });
            break;
        }
        SensorReading reading { MonotonicTime::now(), { sample.x * standardGravity / 1000, sample.y * standardGravity / 1000, sample.z * standardGravity / 1000, 0 } };
        RunLoop::mainSingleton().dispatch([this, generation, reading] {
            if (generation == m_generation)
                didReceivePlatformReading(SensorType::Accelerometer, reading);
        });

        Locker locker { m_lock };
        if (m_stopping)
            break;
        m_condition.waitFor(m_lock, Seconds(1 / m_frequency), [this] {
            assertIsHeld(m_lock);
            return m_stopping;
        });
        if (m_stopping)
            break;
    }
    close(fd);
}

} // namespace

std::unique_ptr<SensorBackend> SensorBackend::create()
{
    return makeUnique<SensorBackendHaiku>();
}

} // namespace WebKit

#endif // ENABLE(GENERIC_SENSORS) && PLATFORM(HAIKU)
