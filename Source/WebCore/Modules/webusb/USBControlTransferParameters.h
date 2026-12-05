/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include "USBRecipient.h"
#include "USBRequestType.h"
namespace WebCore {
struct USBControlTransferParameters {
    USBRequestType requestType;
    USBRecipient recipient;
    uint8_t request;
    uint16_t value;
    uint16_t index;
};
}
