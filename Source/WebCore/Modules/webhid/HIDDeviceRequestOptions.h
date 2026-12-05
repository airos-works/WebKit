/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include "HIDDeviceFilter.h"
#include <wtf/Vector.h>
namespace WebCore {
struct HIDDeviceRequestOptions {
    Vector<HIDDeviceFilter> filters;
    Vector<HIDDeviceFilter> exclusionFilters;
};
}
