/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "OrientationSensor.h"

#if ENABLE(GENERIC_SENSORS)

#include "DOMMatrix.h"
#include <cmath>
#include <wtf/MathExtras.h>
#include <wtf/TZoneMallocInlines.h>

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(OrientationSensor);
WTF_MAKE_TZONE_ALLOCATED_IMPL(AbsoluteOrientationSensor);
WTF_MAKE_TZONE_ALLOCATED_IMPL(RelativeOrientationSensor);

OrientationSensor::OrientationSensor(ScriptExecutionContext& context, SensorType type, const OrientationSensorOptions& options)
    : Sensor(context, type, options.frequency)
    , m_frame(options.referenceFrame == OrientationSensorLocalCoordinateSystem::Screen ? Frame::Screen : Frame::Device)
{
}

// https://w3c.github.io/orientation-sensor/#construct-an-orientation-sensor-object
template<typename SensorClass>
ExceptionOr<Ref<SensorClass>> OrientationSensor::create(ScriptExecutionContext& context, SensorType type, std::initializer_list<PermissionsPolicy::Feature> features, OrientationSensorOptions&& options)
{
    auto check = checkConstruction(context, features, "orientation sensor"_s, options.frequency);
    if (check.hasException())
        return check.releaseException();
    return createSuspendable<SensorClass>(context, type, options);
}

// The absolute orientation is fused from the accelerometer, gyroscope and
// magnetometer; the relative one from the first two.
ExceptionOr<Ref<AbsoluteOrientationSensor>> AbsoluteOrientationSensor::create(ScriptExecutionContext& context, OrientationSensorOptions&& options)
{
    return OrientationSensor::create<AbsoluteOrientationSensor>(context, SensorType::AbsoluteOrientation,
        { PermissionsPolicy::Feature::Accelerometer, PermissionsPolicy::Feature::Gyroscope, PermissionsPolicy::Feature::Magnetometer }, WTF::move(options));
}

ExceptionOr<Ref<RelativeOrientationSensor>> RelativeOrientationSensor::create(ScriptExecutionContext& context, OrientationSensorOptions&& options)
{
    return OrientationSensor::create<RelativeOrientationSensor>(context, SensorType::RelativeOrientation,
        { PermissionsPolicy::Feature::Accelerometer, PermissionsPolicy::Feature::Gyroscope }, WTF::move(options));
}

// https://w3c.github.io/orientation-sensor/#orientationsensor-local-coordinate-system:
// in the screen's coordinates, which are the device's turned by the screen's
// angle about z, a vector of the screen reads in the device's as turned by
// minus that angle: q_screen = q * (rotation by -angle about z).
std::optional<std::array<double, 4>> OrientationSensor::screenQuaternion() const
{
    auto x = value(0);
    if (!x)
        return std::nullopt;
    std::array<double, 4> q { *x, *value(1), *value(2), *value(3) };
    unsigned angle = m_frame == Frame::Screen ? screenAngle() : 0;
    if (!angle)
        return q;
    double half = -deg2rad(static_cast<double>(angle)) / 2;
    double s = std::sin(half);
    double c = std::cos(half);
    return std::array<double, 4> {
        q[0] * c + q[1] * s,
        q[1] * c - q[0] * s,
        q[3] * s + q[2] * c,
        q[3] * c - q[2] * s,
    };
}

std::optional<Vector<double>> OrientationSensor::quaternion() const
{
    auto q = screenQuaternion();
    if (!q)
        return std::nullopt;
    return Vector<double> { (*q)[0], (*q)[1], (*q)[2], (*q)[3] };
}

std::array<double, 16> OrientationSensor::rotationMatrix(double x, double y, double z, double w)
{
    return {
        1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), 0,
        2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w), 0,
        2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y), 0,
        0, 0, 0, 1,
    };
}

// https://w3c.github.io/orientation-sensor/#orientationsensor-populatematrix
ExceptionOr<void> OrientationSensor::populateMatrix(RotationMatrixType&& target)
{
    auto checkLength = [](auto& array) -> ExceptionOr<void> {
        if (array->length() < 16)
            return Exception { ExceptionCode::TypeError, "Target buffer must have at least 16 elements."_s };
        return { };
    };
    auto check = WTF::switchOn(target,
        [&](Ref<Float32Array>& array) { return checkLength(array); },
        [&](Ref<Float64Array>& array) { return checkLength(array); },
        [](Ref<DOMMatrix>&) -> ExceptionOr<void> { return { }; });
    if (check.hasException())
        return check.releaseException();

    auto q = screenQuaternion();
    if (!q)
        return Exception { ExceptionCode::NotReadableError, "Sensor data is not available."_s };
    auto matrix = rotationMatrix((*q)[0], (*q)[1], (*q)[2], (*q)[3]);

    WTF::switchOn(target,
        [&](Ref<Float32Array>& array) {
            auto span = array->typedMutableSpan();
            for (size_t i = 0; i < 16; ++i)
                span[i] = matrix[i];
        },
        [&](Ref<Float64Array>& array) {
            auto span = array->typedMutableSpan();
            for (size_t i = 0; i < 16; ++i)
                span[i] = matrix[i];
        },
        [&](Ref<DOMMatrix>& domMatrix) {
            // DOMMatrix's m<row><column>, as the specification sets them.
            domMatrix->setM11(matrix[0]);
            domMatrix->setM12(matrix[1]);
            domMatrix->setM13(matrix[2]);
            domMatrix->setM14(matrix[3]);
            domMatrix->setM21(matrix[4]);
            domMatrix->setM22(matrix[5]);
            domMatrix->setM23(matrix[6]);
            domMatrix->setM24(matrix[7]);
            domMatrix->setM31(matrix[8]);
            domMatrix->setM32(matrix[9]);
            domMatrix->setM33(matrix[10]);
            domMatrix->setM34(matrix[11]);
            domMatrix->setM41(matrix[12]);
            domMatrix->setM42(matrix[13]);
            domMatrix->setM43(matrix[14]);
            domMatrix->setM44(matrix[15]);
        });
    return { };
}

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS)
