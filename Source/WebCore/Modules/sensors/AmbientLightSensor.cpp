/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "AmbientLightSensor.h"

#if ENABLE(GENERIC_SENSORS)

#include <cmath>
#include <wtf/TZoneMallocInlines.h>

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(AmbientLightSensor);

// https://w3c.github.io/ambient-light/#reduce-sensor-accuracy
static constexpr double illuminanceRoundingMultiple = 50;
static constexpr double illuminanceThreshold = 25;

static double roundIlluminance(double lux)
{
    return std::round(lux / illuminanceRoundingMultiple) * illuminanceRoundingMultiple;
}

AmbientLightSensor::AmbientLightSensor(ScriptExecutionContext& context, const SensorOptions& options)
    : Sensor(context, SensorType::AmbientLight, options.frequency)
{
}

ExceptionOr<Ref<AmbientLightSensor>> AmbientLightSensor::create(ScriptExecutionContext& context, SensorOptions&& options)
{
    auto check = checkConstruction(context, { PermissionsPolicy::Feature::AmbientLightSensor }, "ambient light sensor"_s, options.frequency);
    if (check.hasException())
        return check.releaseException();
    return createSuspendable<AmbientLightSensor>(context, options);
}

std::optional<double> AmbientLightSensor::illuminance() const
{
    auto lux = value(0);
    if (!lux)
        return std::nullopt;
    return roundIlluminance(*lux);
}

// https://w3c.github.io/ambient-light/#ambient-light-threshold-check-algorithm
bool AmbientLightSensor::isSignificantChange(const SensorReading& latest, const SensorReading& reading) const
{
    if (std::abs(reading.values[0] - latest.values[0]) < illuminanceThreshold)
        return false;
    return roundIlluminance(reading.values[0]) != roundIlluminance(latest.values[0]);
}

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS)
