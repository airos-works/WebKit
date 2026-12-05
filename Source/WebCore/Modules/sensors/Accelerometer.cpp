/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "Accelerometer.h"

#if ENABLE(GENERIC_SENSORS)

#include <wtf/TZoneMallocInlines.h>

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(Accelerometer);
WTF_MAKE_TZONE_ALLOCATED_IMPL(LinearAccelerationSensor);
WTF_MAKE_TZONE_ALLOCATED_IMPL(GravitySensor);

Accelerometer::Accelerometer(ScriptExecutionContext& context, SensorType type, const AccelerometerSensorOptions& options)
    : Sensor(context, type, options.frequency)
    , m_frame(options.referenceFrame == AccelerometerLocalCoordinateSystem::Screen ? Frame::Screen : Frame::Device)
{
}

// https://w3c.github.io/accelerometer/#construct-an-accelerometer-object
template<typename SensorClass>
ExceptionOr<Ref<SensorClass>> Accelerometer::create(ScriptExecutionContext& context, SensorType type, AccelerometerSensorOptions&& options)
{
    auto check = checkConstruction(context, { PermissionsPolicy::Feature::Accelerometer }, "accelerometer"_s, options.frequency);
    if (check.hasException())
        return check.releaseException();
    return createSuspendable<SensorClass>(context, type, options);
}

ExceptionOr<Ref<Accelerometer>> Accelerometer::create(ScriptExecutionContext& context, AccelerometerSensorOptions&& options)
{
    return create<Accelerometer>(context, SensorType::Accelerometer, WTF::move(options));
}

ExceptionOr<Ref<LinearAccelerationSensor>> LinearAccelerationSensor::create(ScriptExecutionContext& context, AccelerometerSensorOptions&& options)
{
    return Accelerometer::create<LinearAccelerationSensor>(context, SensorType::LinearAcceleration, WTF::move(options));
}

ExceptionOr<Ref<GravitySensor>> GravitySensor::create(ScriptExecutionContext& context, AccelerometerSensorOptions&& options)
{
    return Accelerometer::create<GravitySensor>(context, SensorType::Gravity, WTF::move(options));
}

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS)
