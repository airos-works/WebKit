/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS)

#include <optional>

namespace WebCore {

struct SensorOptions {
    std::optional<double> frequency;
};

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS)
