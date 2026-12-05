/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "Gyroscope.h"

#if ENABLE(GENERIC_SENSORS)

#include <wtf/TZoneMallocInlines.h>

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(Gyroscope);

Gyroscope::Gyroscope(ScriptExecutionContext& context, const GyroscopeSensorOptions& options)
    : Sensor(context, SensorType::Gyroscope, options.frequency)
    , m_frame(options.referenceFrame == GyroscopeLocalCoordinateSystem::Screen ? Frame::Screen : Frame::Device)
{
}

ExceptionOr<Ref<Gyroscope>> Gyroscope::create(ScriptExecutionContext& context, GyroscopeSensorOptions&& options)
{
    auto check = checkConstruction(context, { PermissionsPolicy::Feature::Gyroscope }, "gyroscope"_s, options.frequency);
    if (check.hasException())
        return check.releaseException();
    return createSuspendable<Gyroscope>(context, options);
}

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS)
