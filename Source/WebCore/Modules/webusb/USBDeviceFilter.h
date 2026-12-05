/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include <optional>
#include <wtf/text/WTFString.h>
namespace WebCore {
struct USBDeviceFilter {
    std::optional<uint16_t> vendorId;
    std::optional<uint16_t> productId;
    std::optional<uint8_t> classCode;
    std::optional<uint8_t> subclassCode;
    std::optional<uint8_t> protocolCode;
    String serialNumber;
};
}
