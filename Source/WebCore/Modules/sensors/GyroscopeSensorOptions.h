/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS)

#include "SensorOptions.h"

namespace WebCore {

enum class GyroscopeLocalCoordinateSystem : bool { Device, Screen };

struct GyroscopeSensorOptions : SensorOptions {
    using LocalCoordinateSystem = GyroscopeLocalCoordinateSystem;
    GyroscopeLocalCoordinateSystem referenceFrame { GyroscopeLocalCoordinateSystem::Device };
};

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS)
