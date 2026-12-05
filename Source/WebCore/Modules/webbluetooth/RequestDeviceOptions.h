/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include "BufferSource.h"
#include <wtf/Vector.h>
#include <wtf/Variant.h>
#include <wtf/text/WTFString.h>
namespace WebCore {
using BluetoothUUIDValue = Variant<String, uint32_t>;
struct BluetoothDataFilterInit { std::optional<BufferSource> dataPrefix, mask; };
struct BluetoothManufacturerDataFilterInit : BluetoothDataFilterInit { uint16_t companyIdentifier; };
struct BluetoothServiceDataFilterInit : BluetoothDataFilterInit { BluetoothUUIDValue service; };
struct BluetoothLEScanFilterInit {
    std::optional<Vector<BluetoothUUIDValue>> services;
    String name, namePrefix;
    std::optional<Vector<BluetoothManufacturerDataFilterInit>> manufacturerData;
    std::optional<Vector<BluetoothServiceDataFilterInit>> serviceData;
};
struct RequestDeviceOptions {
    std::optional<Vector<BluetoothLEScanFilterInit>> filters, exclusionFilters;
    Vector<BluetoothUUIDValue> optionalServices;
    Vector<uint16_t> optionalManufacturerData;
    bool acceptAllDevices { false };
};
}
