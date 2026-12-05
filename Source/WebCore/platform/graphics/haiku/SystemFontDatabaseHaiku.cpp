/*
 * Copyright (C) 2018 Sony Interactive Entertainment Inc.
 * Copyright (C) 2022 Apple Inc. All rights reserved.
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

#include "config.h"
#include "SystemFontDatabase.h"

#include "WebKitFontFamilyNames.h"
#include <algorithm>
#include <interface/Font.h>

namespace WebCore {

// The system font shorthands (caption, menu, -webkit-small-control...) name
// the system's own font: form controls, which the user agent stylesheet sets
// in -webkit-small-control, take it when a page gives them no font of its
// own. This used to answer with the standard family, Times, so every such
// control came out in a serif font, which looked like a missing font.
auto SystemFontDatabase::platformSystemFontShorthandInfo(FontShorthand fontShorthand) -> SystemFontShorthandInfo
{
    const BFont* font = fontShorthand == FontShorthand::Caption ? be_bold_font : be_plain_font;
    font_family family;
    font_style style;
    font->GetFamilyAndStyle(&family, &style);
    // Haiku font sizes are points at 72 dpi, which are CSS pixels; app_server
    // scales them to the display's density, as the page's scale factor does.
    float size = std::max(11.0f, be_plain_font->Size());
    if (fontShorthand == FontShorthand::WebkitMiniControl)
        size = std::max(9.0f, size - 2);
    return { AtomString::fromUTF8(family), size, fontShorthand == FontShorthand::Caption ? boldWeightValue() : normalWeightValue() };
}

void SystemFontDatabase::platformInvalidate()
{
}

} // namespace WebCore
