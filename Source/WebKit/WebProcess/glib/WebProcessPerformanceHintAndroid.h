/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#if USE(SUMMIT) && OS(ANDROID)

namespace WebKit {

// Tells Android how much work the web process's main thread does, so that it
// runs on a fast core at a high clock while it has work (ADPF hints), as
// Chrome's renderer does. SUMMIT_PERFORMANCE_HINTS=0 turns it off.
void startPerformanceHintsForMainThreadAndroid();

} // namespace WebKit

#endif
