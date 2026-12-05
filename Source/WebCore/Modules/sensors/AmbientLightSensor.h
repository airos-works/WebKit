/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS)

#include "Sensor.h"
#include "SensorOptions.h"

namespace WebCore {

// https://w3c.github.io/ambient-light/: the light falling on the device, in
// lux, rounded to 50 lux and changed only by 25 lux or more, as the
// specification asks (so that light can't be used to read the screen).
class AmbientLightSensor final : public Sensor {
    WTF_MAKE_TZONE_ALLOCATED(AmbientLightSensor);
public:
    static ExceptionOr<Ref<AmbientLightSensor>> create(ScriptExecutionContext&, SensorOptions&&);

    std::optional<double> illuminance() const;

private:
    friend class Sensor;
    AmbientLightSensor(ScriptExecutionContext&, const SensorOptions&);

    bool isSignificantChange(const SensorReading&, const SensorReading&) const final;
    enum EventTargetInterfaceType eventTargetInterface() const final { return EventTargetInterfaceType::AmbientLightSensor; }
};

} // namespace WebCore

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::AmbientLightSensor)
    static bool isType(const WebCore::EventTarget& target) { return target.eventTargetInterface() == WebCore::EventTargetInterfaceType::AmbientLightSensor; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // ENABLE(GENERIC_SENSORS)
