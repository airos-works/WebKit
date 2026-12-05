/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS) && ENABLE(DEVICE_ORIENTATION) && !PLATFORM(IOS_FAMILY)

#include "DeviceMotionClient.h"
#include "DeviceMotionData.h"
#include "DeviceOrientationClient.h"
#include "DeviceOrientationData.h"
#include "SensorController.h"
#include <wtf/CheckedPtr.h>
#include <wtf/RefCounted.h>
#include <wtf/WeakPtr.h>

namespace WebCore {

// DeviceMotionEvent from the page's sensors: accelerationIncludingGravity is
// the accelerometer, acceleration the linear acceleration, rotationRate the
// gyroscope; one event per accelerometer reading while the page is visible.
// A device without an accelerometer gets one event with every value null.
class SensorDeviceMotionClient final : public DeviceMotionClient, public SensorObserver, public CanMakeCheckedPtr<SensorDeviceMotionClient>, public RefCounted<SensorDeviceMotionClient> {
    WTF_MAKE_TZONE_ALLOCATED(SensorDeviceMotionClient);
    WTF_OVERRIDE_DELETE_FOR_CHECKED_PTR(SensorDeviceMotionClient);
public:
    explicit SensorDeviceMotionClient(Page&);
    ~SensorDeviceMotionClient();

    void ref() const final { RefCounted::ref(); }
    void deref() const final { RefCounted::deref(); }

    uint32_t checkedPtrCount() const final { return CanMakeCheckedPtr::checkedPtrCount(); }
    uint32_t checkedPtrCountWithoutThreadCheck() const final { return CanMakeCheckedPtr::checkedPtrCountWithoutThreadCheck(); }
    void incrementCheckedPtrCount() const final { CanMakeCheckedPtr::incrementCheckedPtrCount(); }
    void decrementCheckedPtrCount() const final { CanMakeCheckedPtr::decrementCheckedPtrCount(); }
    void setDidBeginCheckedPtrDeletion() final { CanMakeCheckedPtr::setDidBeginCheckedPtrDeletion(); }

private:
    // DeviceMotionClient
    void setController(DeviceMotionController*) final { }
    void startUpdating() final;
    void stopUpdating() final;
    DeviceMotionData* lastMotion() const final { return m_lastMotion.get(); }
    void deviceMotionControllerDestroyed() final { }

    // SensorObserver
    void sensorReadingChanged(SensorType, const SensorReading&) final;
    void sensorFailed(SensorType) final;

    void dispatch(Ref<DeviceMotionData>&&);

    WeakPtr<Page> m_page;
    bool m_updating { false };
    std::optional<SensorReading> m_linearAcceleration;
    std::optional<SensorReading> m_rotationRate;
    std::optional<MonotonicTime> m_previousTimestamp;
    RefPtr<DeviceMotionData> m_lastMotion;
};

// DeviceOrientationEvent from the page's sensors: the relative orientation
// sensor (absolute false), else the absolute one (absolute true), as
// Chromium. Without either (no gyroscope) only beta and gamma are known, from
// which way gravity pulls; alpha is null and absolute false. A device without
// an accelerometer gets one event with every angle null.
class SensorDeviceOrientationClient final : public DeviceOrientationClient, public SensorObserver, public CanMakeCheckedPtr<SensorDeviceOrientationClient>, public RefCounted<SensorDeviceOrientationClient> {
    WTF_MAKE_TZONE_ALLOCATED(SensorDeviceOrientationClient);
    WTF_OVERRIDE_DELETE_FOR_CHECKED_PTR(SensorDeviceOrientationClient);
public:
    explicit SensorDeviceOrientationClient(Page&);
    ~SensorDeviceOrientationClient();

    void ref() const final { RefCounted::ref(); }
    void deref() const final { RefCounted::deref(); }

    uint32_t checkedPtrCount() const final { return CanMakeCheckedPtr::checkedPtrCount(); }
    uint32_t checkedPtrCountWithoutThreadCheck() const final { return CanMakeCheckedPtr::checkedPtrCountWithoutThreadCheck(); }
    void incrementCheckedPtrCount() const final { CanMakeCheckedPtr::incrementCheckedPtrCount(); }
    void decrementCheckedPtrCount() const final { CanMakeCheckedPtr::decrementCheckedPtrCount(); }
    void setDidBeginCheckedPtrDeletion() final { CanMakeCheckedPtr::setDidBeginCheckedPtrDeletion(); }

    // The tilt (beta, gamma) of a device on which gravity pulls this way, in
    // degrees, as the DeviceOrientation Event specification defines them.
    static std::pair<double, double> tiltFromGravity(double x, double y, double z);
    // Alpha, beta and gamma (degrees) of the orientation a unit quaternion
    // (x, y, z, w) turns the device by.
    static std::array<double, 3> anglesFromQuaternion(double x, double y, double z, double w);

private:
    // DeviceOrientationClient
    void setController(DeviceOrientationController*) final { }
    void startUpdating() final;
    void stopUpdating() final;
    DeviceOrientationData* lastOrientation() const final { return m_lastOrientation.get(); }
    void deviceOrientationControllerDestroyed() final { }

    // SensorObserver
    void sensorReadingChanged(SensorType, const SensorReading&) final;
    void sensorFailed(SensorType) final;

    void dispatch(Ref<DeviceOrientationData>&&);

    void observe(SensorType);

    WeakPtr<Page> m_page;
    bool m_updating { false };
    // The sensor the events are made from now.
    SensorType m_source { SensorType::RelativeOrientation };
    RefPtr<DeviceOrientationData> m_lastOrientation;
};

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS) && ENABLE(DEVICE_ORIENTATION) && !PLATFORM(IOS_FAMILY)
