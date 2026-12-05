/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

namespace WebKit {

class WebPreferences;

// The preferences Summit gives every web page, on air/OS (WebView.cpp) and
// Android (WebKitWebView.cpp): the web features it ships beyond the port
// defaults, each with its SUMMIT_* switch. One list, so that both systems
// show the web the same features (and score the same in Interop).
void applySummitWebPagePreferences(WebPreferences&);

// Whether SUMMIT_PREF_OFF (a comma-separated list) names this preference.
bool summitPreferenceOff(const char* name);

} // namespace WebKit
