/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "SensorDeviceClients.h"

#if ENABLE(GENERIC_SENSORS) && ENABLE(DEVICE_ORIENTATION) && !PLATFORM(IOS_FAMILY)

#include "DeviceMotionController.h"
#include "DeviceOrientationController.h"
#include "Page.h"
#include <algorithm>
#include <cmath>
#include <wtf/MathExtras.h>
#include <wtf/TZoneMallocInlines.h>

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(SensorDeviceMotionClient);
WTF_MAKE_TZONE_ALLOCATED_IMPL(SensorDeviceOrientationClient);

// Device motion and orientation events come as often as Chromium sends them.
static constexpr double deviceEventFrequency = maximumSensorFrequency;

SensorDeviceMotionClient::SensorDeviceMotionClient(Page& page)
    : m_page(page)
{
}

SensorDeviceMotionClient::~SensorDeviceMotionClient() = default;

void SensorDeviceMotionClient::startUpdating()
{
    CheckedPtr controller = SensorController::from(m_page.get());
    if (!controller || m_updating)
        return;
    m_updating = true;
    controller->addObserver(SensorType::LinearAcceleration, *this, deviceEventFrequency);
    controller->addObserver(SensorType::Gyroscope, *this, deviceEventFrequency);
    controller->addObserver(SensorType::Accelerometer, *this, deviceEventFrequency);
}

void SensorDeviceMotionClient::stopUpdating()
{
    if (!m_updating)
        return;
    m_updating = false;
    m_linearAcceleration = std::nullopt;
    m_rotationRate = std::nullopt;
    m_previousTimestamp = std::nullopt;
    if (CheckedPtr controller = SensorController::from(m_page.get())) {
        controller->removeObserver(SensorType::Accelerometer, *this);
        controller->removeObserver(SensorType::LinearAcceleration, *this);
        controller->removeObserver(SensorType::Gyroscope, *this);
    }
}

void SensorDeviceMotionClient::sensorReadingChanged(SensorType type, const SensorReading& reading)
{
    switch (type) {
    case SensorType::LinearAcceleration:
        m_linearAcceleration = reading;
        return;
    case SensorType::Gyroscope:
        m_rotationRate = reading;
        return;
    case SensorType::Accelerometer:
        break;
    default:
        return;
    }

    auto& values = reading.values;
    auto accelerationIncludingGravity = DeviceMotionData::Acceleration::create(values[0], values[1], values[2]);
    RefPtr<DeviceMotionData::Acceleration> acceleration;
    if (m_linearAcceleration) {
        auto& linear = m_linearAcceleration->values;
        acceleration = DeviceMotionData::Acceleration::create(linear[0], linear[1], linear[2]);
    }
    RefPtr<DeviceMotionData::RotationRate> rotationRate;
    if (m_rotationRate) {
        // alpha turns about z, beta about x, gamma about y; degrees per second.
        auto& rate = m_rotationRate->values;
        rotationRate = DeviceMotionData::RotationRate::create(rad2deg(rate[2]), rad2deg(rate[0]), rad2deg(rate[1]));
    }
    // The interval is the constant rate the hardware is read at, in milliseconds.
    dispatch(DeviceMotionData::create(WTF::move(acceleration), WTF::move(accelerationIncludingGravity), WTF::move(rotationRate), 1000 / deviceEventFrequency));
}

void SensorDeviceMotionClient::sensorFailed(SensorType type)
{
    switch (type) {
    case SensorType::LinearAcceleration:
        m_linearAcceleration = std::nullopt;
        return;
    case SensorType::Gyroscope:
        m_rotationRate = std::nullopt;
        return;
    case SensorType::Accelerometer:
        // "If an implementation can never provide motion information, the
        // event should be fired with all properties set to null."
        dispatch(DeviceMotionData::create());
        return;
    default:
        return;
    }
}

void SensorDeviceMotionClient::dispatch(Ref<DeviceMotionData>&& data)
{
    m_lastMotion = data.copyRef();
    RefPtr page = m_page.get();
    if (!page || !page->isVisible())
        return;
    if (CheckedPtr controller = DeviceMotionController::from(page.get()))
        controller->didChangeDeviceMotion(data.ptr());
}

SensorDeviceOrientationClient::SensorDeviceOrientationClient(Page& page)
    : m_page(page)
{
}

SensorDeviceOrientationClient::~SensorDeviceOrientationClient() = default;

std::pair<double, double> SensorDeviceOrientationClient::tiltFromGravity(double x, double y, double z)
{
    // The device turned by beta about x, then by gamma about the new y, reads
    // "up" (the accelerometer of a device at rest) as
    //     (-cos(beta) sin(gamma), sin(beta), cos(beta) cos(gamma)),
    // with beta in [-180, 180) and gamma in [-90, 90), so cos(gamma) >= 0.
    double length = std::hypot(x, y, z);
    if (!length)
        return { 0, 0 };
    x /= length;
    y /= length;
    z /= length;

    double cosBeta = std::hypot(x, z);
    if (z < 0)
        cosBeta = -cosBeta;
    double beta = rad2deg(std::atan2(y, cosBeta));
    if (beta >= 180)
        beta -= 360;

    double gamma = z ? rad2deg(std::atan(-x / z)) : (x ? -90 : 0);
    if (gamma >= 90)
        gamma -= 180;
    return { beta, gamma };
}

std::array<double, 3> SensorDeviceOrientationClient::anglesFromQuaternion(double x, double y, double z, double w)
{
    // The rotation matrix R = Rz(alpha) Rx(beta) Ry(gamma) of the
    // specification, row by row (r[0..8]), read back into the angles as
    // Chromium does: beta in [-180, 180), gamma in [-90, 90), alpha in [0, 360).
    double r1 = 2 * (x * y - z * w);
    double r3 = 2 * (x * y + z * w);
    double r0 = 1 - 2 * (y * y + z * z);
    double r4 = 1 - 2 * (x * x + z * z);
    double r6 = 2 * (x * z - y * w);
    double r7 = std::clamp(2 * (y * z + x * w), -1.0, 1.0);
    double r8 = 1 - 2 * (x * x + y * y);

    double alpha, beta, gamma;
    auto backFacing = [&] {
        // cos(beta) < 0: beta beyond ±90°.
        alpha = std::atan2(r1, -r4);
        beta = -std::asin(r7);
        beta += beta >= 0 ? -std::numbers::pi : std::numbers::pi;
    };
    if (r8 > 0) {
        alpha = std::atan2(-r1, r4);
        beta = std::asin(r7);
        gamma = std::atan2(-r6, r8);
    } else if (r8 < 0) {
        backFacing();
        gamma = std::atan2(r6, -r8);
    } else if (r6 > 0) {
        alpha = std::atan2(-r1, r4);
        beta = std::asin(r7);
        gamma = -piOverTwoDouble;
    } else if (r6 < 0) {
        backFacing();
        gamma = -piOverTwoDouble;
    } else {
        // Gimbal lock: the device stands on its bottom or top edge.
        alpha = std::atan2(r3, r0);
        beta = r7 > 0 ? piOverTwoDouble : -piOverTwoDouble;
        gamma = 0;
    }
    if (alpha < 0)
        alpha += 2 * std::numbers::pi;
    return { rad2deg(alpha), rad2deg(beta), rad2deg(gamma) };
}

void SensorDeviceOrientationClient::observe(SensorType type)
{
    m_source = type;
    if (CheckedPtr controller = SensorController::from(m_page.get()))
        controller->addObserver(type, *this, deviceEventFrequency);
}

void SensorDeviceOrientationClient::startUpdating()
{
    if (!SensorController::from(m_page.get()) || m_updating)
        return;
    m_updating = true;
    observe(SensorType::RelativeOrientation);
}

void SensorDeviceOrientationClient::stopUpdating()
{
    if (!m_updating)
        return;
    m_updating = false;
    if (CheckedPtr controller = SensorController::from(m_page.get()))
        controller->removeObserver(m_source, *this);
}

void SensorDeviceOrientationClient::sensorReadingChanged(SensorType type, const SensorReading& reading)
{
    if (type != m_source)
        return;
    auto& values = reading.values;
    if (type == SensorType::Gravity) {
        auto [beta, gamma] = tiltFromGravity(values[0], values[1], values[2]);
        dispatch(DeviceOrientationData::create(std::nullopt, beta, gamma, false));
        return;
    }
    auto [alpha, beta, gamma] = anglesFromQuaternion(values[0], values[1], values[2], values[3]);
    dispatch(DeviceOrientationData::create(alpha, beta, gamma, type == SensorType::AbsoluteOrientation));
}

void SensorDeviceOrientationClient::sensorFailed(SensorType type)
{
    if (type != m_source || !m_updating)
        return;
    switch (type) {
    case SensorType::RelativeOrientation:
        observe(SensorType::AbsoluteOrientation);
        return;
    case SensorType::AbsoluteOrientation:
        observe(SensorType::Gravity);
        return;
    default:
        // "If an implementation can never provide orientation information, the
        // event should be fired with the alpha, beta and gamma attributes set to null."
        dispatch(DeviceOrientationData::create());
        return;
    }
}

void SensorDeviceOrientationClient::dispatch(Ref<DeviceOrientationData>&& data)
{
    m_lastOrientation = data.copyRef();
    RefPtr page = m_page.get();
    if (!page || !page->isVisible())
        return;
    if (CheckedPtr controller = DeviceOrientationController::from(page.get()))
        controller->didChangeDeviceOrientation(data.ptr());
}

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS) && ENABLE(DEVICE_ORIENTATION) && !PLATFORM(IOS_FAMILY)
