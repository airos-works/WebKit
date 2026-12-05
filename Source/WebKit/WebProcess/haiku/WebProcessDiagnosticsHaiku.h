/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

namespace WebKit {

// Registers the web process's diagnostics topics and starts the thread that
// answers them (ProcessDiagnosticsHaiku.h). Main thread, once.
void startWebProcessDiagnosticsHaiku();

} // namespace WebKit
