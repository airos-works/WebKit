/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS)

#include "SensorOptions.h"

namespace WebCore {

enum class AccelerometerLocalCoordinateSystem : bool { Device, Screen };

struct AccelerometerSensorOptions : SensorOptions {
    using LocalCoordinateSystem = AccelerometerLocalCoordinateSystem;
    AccelerometerLocalCoordinateSystem referenceFrame { AccelerometerLocalCoordinateSystem::Device };
};

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS)
