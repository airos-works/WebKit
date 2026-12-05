/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS)

#include "AccelerometerSensorOptions.h"
#include "Sensor.h"

namespace WebCore {

// https://w3c.github.io/accelerometer/: Accelerometer, and, below, the
// LinearAccelerationSensor and GravitySensor made from it.
class Accelerometer : public Sensor {
    WTF_MAKE_TZONE_ALLOCATED(Accelerometer);
public:
    static ExceptionOr<Ref<Accelerometer>> create(ScriptExecutionContext&, AccelerometerSensorOptions&&);

    std::optional<double> x() const { return axis(0, m_frame); }
    std::optional<double> y() const { return axis(1, m_frame); }
    std::optional<double> z() const { return axis(2, m_frame); }

protected:
    Accelerometer(ScriptExecutionContext&, SensorType, const AccelerometerSensorOptions&);

    template<typename SensorClass>
    static ExceptionOr<Ref<SensorClass>> create(ScriptExecutionContext&, SensorType, AccelerometerSensorOptions&&);

private:
    friend class Sensor;
    enum EventTargetInterfaceType eventTargetInterface() const override { return EventTargetInterfaceType::Accelerometer; }

    const Frame m_frame;
};

class LinearAccelerationSensor final : public Accelerometer {
    WTF_MAKE_TZONE_ALLOCATED(LinearAccelerationSensor);
public:
    static ExceptionOr<Ref<LinearAccelerationSensor>> create(ScriptExecutionContext&, AccelerometerSensorOptions&&);

private:
    friend class Sensor;
    LinearAccelerationSensor(ScriptExecutionContext& context, SensorType type, const AccelerometerSensorOptions& options)
        : Accelerometer(context, type, options) { }
    enum EventTargetInterfaceType eventTargetInterface() const final { return EventTargetInterfaceType::LinearAccelerationSensor; }
};

class GravitySensor final : public Accelerometer {
    WTF_MAKE_TZONE_ALLOCATED(GravitySensor);
public:
    static ExceptionOr<Ref<GravitySensor>> create(ScriptExecutionContext&, AccelerometerSensorOptions&&);

private:
    friend class Sensor;
    GravitySensor(ScriptExecutionContext& context, SensorType type, const AccelerometerSensorOptions& options)
        : Accelerometer(context, type, options) { }
    enum EventTargetInterfaceType eventTargetInterface() const final { return EventTargetInterfaceType::GravitySensor; }
};

} // namespace WebCore

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::Accelerometer)
    static bool isType(const WebCore::EventTarget& target)
    {
        auto type = target.eventTargetInterface();
        return type == WebCore::EventTargetInterfaceType::Accelerometer
            || type == WebCore::EventTargetInterfaceType::LinearAccelerationSensor
            || type == WebCore::EventTargetInterfaceType::GravitySensor;
    }
SPECIALIZE_TYPE_TRAITS_END()

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::LinearAccelerationSensor)
    static bool isType(const WebCore::EventTarget& target) { return target.eventTargetInterface() == WebCore::EventTargetInterfaceType::LinearAccelerationSensor; }
SPECIALIZE_TYPE_TRAITS_END()

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::GravitySensor)
    static bool isType(const WebCore::EventTarget& target) { return target.eventTargetInterface() == WebCore::EventTargetInterfaceType::GravitySensor; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // ENABLE(GENERIC_SENSORS)
