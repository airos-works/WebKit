/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS)

#include "OrientationSensorOptions.h"
#include "Sensor.h"
#include <JavaScriptCore/Float32Array.h>
#include <JavaScriptCore/Float64Array.h>
#include <wtf/Variant.h>

namespace WebCore {

class DOMMatrix;

// https://w3c.github.io/orientation-sensor/: the device's orientation as a
// unit quaternion (x, y, z, w) turning the device's coordinates into the
// Earth's (east, north, up) for AbsoluteOrientationSensor, or into those of a
// fixed start for RelativeOrientationSensor.
class OrientationSensor : public Sensor {
    WTF_MAKE_TZONE_ALLOCATED(OrientationSensor);
public:
    using RotationMatrixType = Variant<Ref<Float32Array>, Ref<Float64Array>, Ref<DOMMatrix>>;

    std::optional<Vector<double>> quaternion() const;
    ExceptionOr<void> populateMatrix(RotationMatrixType&&);

    // The rotation matrix of a unit quaternion (x, y, z, w), row by row.
    static std::array<double, 16> rotationMatrix(double x, double y, double z, double w);

protected:
    OrientationSensor(ScriptExecutionContext&, SensorType, const OrientationSensorOptions&);

    template<typename SensorClass>
    static ExceptionOr<Ref<SensorClass>> create(ScriptExecutionContext&, SensorType, std::initializer_list<PermissionsPolicy::Feature>, OrientationSensorOptions&&);

private:
    std::optional<std::array<double, 4>> screenQuaternion() const;

    const Frame m_frame;
};

class AbsoluteOrientationSensor final : public OrientationSensor {
    WTF_MAKE_TZONE_ALLOCATED(AbsoluteOrientationSensor);
public:
    static ExceptionOr<Ref<AbsoluteOrientationSensor>> create(ScriptExecutionContext&, OrientationSensorOptions&&);

private:
    friend class Sensor;
    AbsoluteOrientationSensor(ScriptExecutionContext& context, SensorType type, const OrientationSensorOptions& options)
        : OrientationSensor(context, type, options) { }
    enum EventTargetInterfaceType eventTargetInterface() const final { return EventTargetInterfaceType::AbsoluteOrientationSensor; }
};

class RelativeOrientationSensor final : public OrientationSensor {
    WTF_MAKE_TZONE_ALLOCATED(RelativeOrientationSensor);
public:
    static ExceptionOr<Ref<RelativeOrientationSensor>> create(ScriptExecutionContext&, OrientationSensorOptions&&);

private:
    friend class Sensor;
    RelativeOrientationSensor(ScriptExecutionContext& context, SensorType type, const OrientationSensorOptions& options)
        : OrientationSensor(context, type, options) { }
    enum EventTargetInterfaceType eventTargetInterface() const final { return EventTargetInterfaceType::RelativeOrientationSensor; }
};

} // namespace WebCore

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::OrientationSensor)
    static bool isType(const WebCore::EventTarget& target)
    {
        auto type = target.eventTargetInterface();
        return type == WebCore::EventTargetInterfaceType::AbsoluteOrientationSensor
            || type == WebCore::EventTargetInterfaceType::RelativeOrientationSensor;
    }
SPECIALIZE_TYPE_TRAITS_END()

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::AbsoluteOrientationSensor)
    static bool isType(const WebCore::EventTarget& target) { return target.eventTargetInterface() == WebCore::EventTargetInterfaceType::AbsoluteOrientationSensor; }
SPECIALIZE_TYPE_TRAITS_END()

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::RelativeOrientationSensor)
    static bool isType(const WebCore::EventTarget& target) { return target.eventTargetInterface() == WebCore::EventTargetInterfaceType::RelativeOrientationSensor; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // ENABLE(GENERIC_SENSORS)
