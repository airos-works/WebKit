/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS)

#include "SensorOptions.h"

namespace WebCore {

enum class MagnetometerLocalCoordinateSystem : bool { Device, Screen };

struct MagnetometerSensorOptions : SensorOptions {
    using LocalCoordinateSystem = MagnetometerLocalCoordinateSystem;
    MagnetometerLocalCoordinateSystem referenceFrame { MagnetometerLocalCoordinateSystem::Device };
};

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS)
