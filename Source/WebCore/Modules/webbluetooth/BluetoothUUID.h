/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WEB_BLUETOOTH)
#include "BluetoothTypesHaiku.h"
#include "ExceptionOr.h"
#include "RequestDeviceOptions.h"
#include <wtf/RefCounted.h>
namespace WebCore {
class BluetoothUUID final : public RefCounted<BluetoothUUID> {
public:
    static ExceptionOr<String> getService(BluetoothUUIDValue&& value) { return resolve(BluetoothHaiku::UUIDKind::Service, value); }
    static ExceptionOr<String> getCharacteristic(BluetoothUUIDValue&& value) { return resolve(BluetoothHaiku::UUIDKind::Characteristic, value); }
    static ExceptionOr<String> getDescriptor(BluetoothUUIDValue&& value) { return resolve(BluetoothHaiku::UUIDKind::Descriptor, value); }
    static String canonicalUUID(uint32_t);
    static ExceptionOr<String> resolve(BluetoothHaiku::UUIDKind, const BluetoothUUIDValue&);
};
}
#endif
