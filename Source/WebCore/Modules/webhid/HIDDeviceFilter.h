/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include <optional>
namespace WebCore {
struct HIDDeviceFilter {
    std::optional<uint32_t> vendorId;
    std::optional<uint16_t> productId;
    std::optional<uint16_t> usagePage;
    std::optional<uint16_t> usage;
};
}
