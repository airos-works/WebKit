/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include <initializer_list>
#include <wtf/JSONValues.h>
#include <wtf/text/ASCIILiteral.h>
#include <wtf/text/StringView.h>

namespace WebKit {

// The key Chrome gives an enum value in its enum objects ("per-origin": PER_ORIGIN).
String webExtensionEnumKey(StringView);
// An enum object: each value under its key (WebExtensionAPIEnumsSummit.cpp).
Ref<JSON::Object> webExtensionEnumObject(std::initializer_list<ASCIILiteral> values);

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
