/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS)

#include "GyroscopeSensorOptions.h"
#include "Sensor.h"

namespace WebCore {

// https://w3c.github.io/gyroscope/#gyroscope-interface: rad/s about each axis.
class Gyroscope final : public Sensor {
    WTF_MAKE_TZONE_ALLOCATED(Gyroscope);
public:
    static ExceptionOr<Ref<Gyroscope>> create(ScriptExecutionContext&, GyroscopeSensorOptions&&);

    std::optional<double> x() const { return axis(0, m_frame); }
    std::optional<double> y() const { return axis(1, m_frame); }
    std::optional<double> z() const { return axis(2, m_frame); }

private:
    friend class Sensor;
    Gyroscope(ScriptExecutionContext&, const GyroscopeSensorOptions&);

    enum EventTargetInterfaceType eventTargetInterface() const final { return EventTargetInterfaceType::Gyroscope; }

    const Frame m_frame;
};

} // namespace WebCore

SPECIALIZE_TYPE_TRAITS_BEGIN(WebCore::Gyroscope)
    static bool isType(const WebCore::EventTarget& target) { return target.eventTargetInterface() == WebCore::EventTargetInterfaceType::Gyroscope; }
SPECIALIZE_TYPE_TRAITS_END()

#endif // ENABLE(GENERIC_SENSORS)
