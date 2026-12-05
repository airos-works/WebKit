/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

// WebCore's CryptoKeyEC.h, which upstream's CTAP code includes for the PIN
// protocol's key agreement, includes this header by its path in WebCore's
// source tree, which is not an include directory of WebKit. This directory
// (UIProcess/WebAuthentication/haiku) is, so the path resolves here, to
// WebCore's own header.

#pragma once

#include "../../../../../../WebCore/crypto/openssl/OpenSSLCryptoUniquePtr.h"
