/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "SensorController.h"

#if ENABLE(GENERIC_SENSORS)

#include "AdvancedPrivacyProtections.h"
#include "Page.h"
#include <numbers>
#include <wtf/TZoneMallocInlines.h>

#if ENABLE(DEVICE_ORIENTATION) && !PLATFORM(IOS_FAMILY)
#include "DeviceMotionController.h"
#include "DeviceOrientationController.h"
#include "SensorDeviceClients.h"
#endif

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(SensorController);

SensorController::SensorController(Page& page, Ref<SensorClient>&& client)
    : m_client(WTF::move(client))
#if USE(SUMMIT)
    , m_page(page)
#endif
{
#if ENABLE(DEVICE_ORIENTATION) && !PLATFORM(IOS_FAMILY)
    m_deviceMotionClient = adoptRef(*new SensorDeviceMotionClient(page));
    m_deviceOrientationClient = adoptRef(*new SensorDeviceOrientationClient(page));
#else
    UNUSED_PARAM(page);
#endif
}

SensorController::~SensorController()
{
    for (size_t index = 0; index < sensorTypeCount; ++index) {
        if (m_entries[index].frequency > 0)
            m_client->stopSensor(static_cast<SensorType>(index));
    }
}

void SensorController::provideTo(Page& page, Ref<SensorClient>&& client)
{
    auto controller = makeUnique<SensorController>(page, WTF::move(client));
#if ENABLE(DEVICE_ORIENTATION) && !PLATFORM(IOS_FAMILY)
    DeviceMotionController::provideTo(page, *controller->m_deviceMotionClient);
    DeviceOrientationController::provideTo(page, *controller->m_deviceOrientationClient);
#endif
    Supplement<Page>::provideTo(&page, supplementName(), WTF::move(controller));
}

SensorController* SensorController::from(Page* page)
{
    // Only provideTo() stores a supplement under this name.
    return static_cast<SensorController*>(Supplement<Page>::from(page, supplementName()));
}

void SensorController::addObserver(SensorType type, SensorObserver& observer, double frequency)
{
    entry(type).observers.set(observer, frequency);
    updateFrequency(type);
}

void SensorController::removeObserver(SensorType type, SensorObserver& observer)
{
    if (entry(type).observers.remove(observer))
        updateFrequency(type);
}

bool SensorController::isRunning(SensorType type) const
{
    return entry(type).frequency > 0;
}

const std::optional<SensorReading>& SensorController::lastReading(SensorType type) const
{
    return entry(type).lastReading;
}

void SensorController::updateFrequency(SensorType type)
{
    auto& entry = this->entry(type);
    double frequency = 0;
    for (auto observer : entry.observers)
        frequency = std::max(frequency, observer.value);
    frequency = std::min(frequency, maximumSensorFrequency);
    if (frequency == entry.frequency)
        return;

    entry.frequency = frequency;
    if (frequency > 0)
        m_client->startSensor(type, frequency);
    else {
        entry.lastReading = std::nullopt;
        m_client->stopSensor(type);
    }
}

#if USE(SUMMIT)
// Fingerprinting protection (Summit #323): readings rounded as Chromium
// rounds them (0.1 m/s², 0.1 °/s), so a sensor's calibration error does not
// tell one device from another; magnetic field to 1 µT and orientation to
// 0.001 of the quaternion.
static SensorReading roundedReading(SensorType type, const SensorReading& reading)
{
    double step = 0;
    switch (type) {
    case SensorType::Accelerometer:
    case SensorType::LinearAcceleration:
    case SensorType::Gravity:
        step = 0.1;
        break;
    case SensorType::Gyroscope:
        step = 0.1 * std::numbers::pi / 180;
        break;
    case SensorType::Magnetometer:
        step = 1;
        break;
    case SensorType::AbsoluteOrientation:
    case SensorType::RelativeOrientation:
        step = 0.001;
        break;
    case SensorType::AmbientLight:
        return reading;
    }
    auto rounded = reading;
    for (auto& value : rounded.values)
        value = std::round(value / step) * step;
    return rounded;
}
#endif

void SensorController::didReceiveReading(SensorType type, const SensorReading& sensorReading)
{
    auto& entry = this->entry(type);
    // A reading sent before the sensor was stopped.
    if (!entry.frequency)
        return;

#if USE(SUMMIT)
    RefPtr page = m_page.get();
    auto reading = page && page->advancedPrivacyProtections().contains(AdvancedPrivacyProtections::FingerprintingProtections)
        ? roundedReading(type, sensorReading) : sensorReading;
#else
    auto& reading = sensorReading;
#endif
    entry.lastReading = reading;
    Vector<WeakPtr<SensorObserver>> observers;
    for (auto observer : entry.observers)
        observers.append(observer.key);
    for (auto& observer : observers) {
        if (observer)
            observer->sensorReadingChanged(type, reading);
    }
}

void SensorController::didFail(SensorType type)
{
    auto& entry = this->entry(type);
    Vector<WeakPtr<SensorObserver>> observers;
    for (auto observer : entry.observers)
        observers.append(observer.key);
    // The platform has let go of the sensor: whoever wants it again starts it again.
    entry.observers.clear();
    entry.frequency = 0;
    entry.lastReading = std::nullopt;
    for (auto& observer : observers) {
        if (observer)
            observer->sensorFailed(type);
    }
}

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS)
