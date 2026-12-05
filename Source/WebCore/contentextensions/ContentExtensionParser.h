/*
 * Copyright (C) 2014 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#pragma once

#if ENABLE(CONTENT_EXTENSIONS)

#include <system_error>
#include <wtf/Forward.h>
#include <wtf/Vector.h>
#if USE(SUMMIT)
#include <wtf/HashSet.h>
#include <wtf/JSONValues.h>
#include <wtf/text/StringHash.h>
#endif

namespace WebCore {

struct CSSParserContext;

namespace ContentExtensions {

class ContentExtensionRule;

enum class CSSSelectorsAllowed : bool {
    No,
    Yes
};

WEBCORE_EXPORT std::expected<Vector<ContentExtensionRule>, std::error_code> parseRuleList(const String&, CSSSelectorsAllowed);
WEBCORE_EXPORT bool isValidCSSSelector(const String&);

#if USE(SUMMIT)
// A list with hiding rules parsed off the main thread, in three steps: the JSON and the hiding rules' selectors
// on any thread, the selectors checked with isValidCSSSelector() on the main thread (the CSS parser needs it), then
// the rules, those with the selectors found invalid left out as parseRuleList(const String&, Yes) leaves them out.
WEBCORE_EXPORT std::expected<Ref<JSON::Array>, std::error_code> parseRuleListJSON(const String&);
WEBCORE_EXPORT Vector<String> cssDisplayNoneSelectors(const JSON::Array&);
WEBCORE_EXPORT std::expected<Vector<ContentExtensionRule>, std::error_code> parseRuleList(const JSON::Array&, const HashSet<String>& invalidSelectors);
#endif

CSSParserContext contentExtensionCSSParserContext();

} // namespace ContentExtensions
} // namespace WebCore

#endif // ENABLE(CONTENT_EXTENSIONS)
