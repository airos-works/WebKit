/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <array>
#include <cstdint>
#include <wtf/Forward.h>

namespace WebKit {

struct ScriptTrackingPrivacyRules;

// Summit's fingerprinting protection (#322, #323), the parts air/OS
// (UIProcess/haiku) and WPE (Android, SummitFingerprintingWPE.cpp) share.

// A browsing context's secret: 32 random bytes, made when the context first
// protects a page. The normal profile, each private session and each
// container have their own, so a new session reads other values.
using SummitFingerprintingSecret = std::array<uint8_t, 32>;
SummitFingerprintingSecret makeSummitFingerprintingSecret();

// The noise salt of url's site under secret: the first 8 bytes of
// HMAC-SHA256(secret, site), site being the registrable domain (else the
// host), lower-cased. Never 0 (the canvas code's "no noise") nor INT64_MAX
// (its "no salt"). So the same site reads the same values in every tab of
// the context, and frames read with their top-level page's salt.
uint64_t summitFingerprintingSalt(const SummitFingerprintingSecret&, const URL&);

// The known-fingerprinting-scripts list (resources/fingerprinting/
// script-sites.txt, one site per line) as the web processes' script tracking
// privacy rules: every process of every pool gets them now, and new ones in
// their creation parameters (summitFingerprintingScriptRules()).
void setSummitFingerprintingScriptHosts(const Vector<String>& sites);
ScriptTrackingPrivacyRules summitFingerprintingScriptRules();

} // namespace WebKit
