/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS)

#include "SensorOptions.h"

namespace WebCore {

enum class OrientationSensorLocalCoordinateSystem : bool { Device, Screen };

struct OrientationSensorOptions : SensorOptions {
    using LocalCoordinateSystem = OrientationSensorLocalCoordinateSystem;
    OrientationSensorLocalCoordinateSystem referenceFrame { OrientationSensorLocalCoordinateSystem::Device };
};

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS)
