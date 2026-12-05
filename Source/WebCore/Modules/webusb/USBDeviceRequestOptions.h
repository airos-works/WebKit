/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include "USBDeviceFilter.h"
#include <wtf/Vector.h>
namespace WebCore {
struct USBDeviceRequestOptions {
    Vector<USBDeviceFilter> filters;
    Vector<USBDeviceFilter> exclusionFilters;
};
}
