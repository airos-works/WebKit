/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS)

#include <array>
#include <optional>
#include <wtf/MonotonicTime.h>

namespace WebCore {

// The platform sensors the Generic Sensor API and the device motion and
// orientation events are made from. Readings are in the device coordinate
// system (x to the right of the screen in its natural orientation, y to its
// top, z out of it) and in the units of the Generic Sensor specifications.
enum class SensorType : uint8_t {
    Accelerometer, // m/s², gravity included: a device at rest reads 9.81 "up"
    LinearAcceleration, // m/s², gravity removed
    Gravity, // m/s², gravity alone
    Gyroscope, // rad/s about x, y and z
    Magnetometer, // µT
    AbsoluteOrientation, // quaternion x, y, z, w, against the Earth
    RelativeOrientation, // quaternion x, y, z, w, against a fixed start
    AmbientLight, // lux in values[0]
};

constexpr size_t sensorTypeCount = 8;

inline std::optional<SensorType> sensorTypeFromInteger(uint8_t value)
{
    if (value >= sensorTypeCount)
        return std::nullopt;
    return static_cast<SensorType>(value);
}

struct SensorReading {
    MonotonicTime timestamp;
    std::array<double, 4> values { };
};

// The fastest any sensor reports, and the rate a Sensor without a frequency
// asks for (as Chromium).
constexpr double maximumSensorFrequency = 60;
constexpr double defaultSensorFrequency = 5;

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS)
