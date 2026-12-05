/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "Magnetometer.h"

#if ENABLE(GENERIC_SENSORS)

#include <wtf/TZoneMallocInlines.h>

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(Magnetometer);

Magnetometer::Magnetometer(ScriptExecutionContext& context, const MagnetometerSensorOptions& options)
    : Sensor(context, SensorType::Magnetometer, options.frequency)
    , m_frame(options.referenceFrame == MagnetometerLocalCoordinateSystem::Screen ? Frame::Screen : Frame::Device)
{
}

ExceptionOr<Ref<Magnetometer>> Magnetometer::create(ScriptExecutionContext& context, MagnetometerSensorOptions&& options)
{
    auto check = checkConstruction(context, { PermissionsPolicy::Feature::Magnetometer }, "magnetometer"_s, options.frequency);
    if (check.hasException())
        return check.releaseException();
    return createSuspendable<Magnetometer>(context, options);
}

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS)
