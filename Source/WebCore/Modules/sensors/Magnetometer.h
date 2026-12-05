/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS)

#include "MagnetometerSensorOptions.h"
#include "Sensor.h"

namespace WebCore {

// https://w3c.github.io/magnetometer/#magnetometer-interface: the magnetic field in µT.
class Magnetometer final : public Sensor {
    WTF_MAKE_TZONE_ALLOCATED(Magnetometer);
public:
    static ExceptionOr<Ref<Magnetometer>> create(ScriptExecutionContext&, MagnetometerSensorOptions&&);

    std::optional<double> x() const { return axis(0, m_frame); }
    std::optional<double> y() const { return axis(1, m_frame); }
    std::optional<double> z() const { return axis(2, m_frame); }

private:
    friend class Sensor;
    Magnetometer(ScriptExecutionContext&, const MagnetometerSensorOptions&);

    enum EventTargetInterfaceType eventTargetInterface() const final { return EventTargetInterfaceType::Magnetometer; }

    const Frame m_frame;
};

} // namespace WebCore

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::Magnetometer)
    static bool isType(const WebCore::EventTarget& target) { return target.eventTargetInterface() == WebCore::EventTargetInterfaceType::Magnetometer; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // ENABLE(GENERIC_SENSORS)
