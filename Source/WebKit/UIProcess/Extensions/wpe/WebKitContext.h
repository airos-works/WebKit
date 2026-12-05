/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

// Summit: on WPE, the shared WebExtensions code includes the Haiku API header
// WebKitContext.h only for its message codes and the Haiku types it uses;
// this stands in for it.
#include "SummitHaikuTypes.h"
#include "WebKitBrowserCommandCodes.h"
