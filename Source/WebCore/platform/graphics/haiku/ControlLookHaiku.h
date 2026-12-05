/*
 * Copyright (C) 2026 Haiku, Inc.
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
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 * NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#pragma once

#if PLATFORM(HAIKU) && USE(SKIA)

#include <wtf/Function.h>
#include <wtf/text/WTFString.h>

class BRect;
class BView;
struct rgb_color;

namespace WebCore {

class FloatRect;
class GraphicsContext;
struct ControlStyle;

// The form controls Haiku applications draw with BControlLook (#114).
enum class ControlLookPartHaiku : uint8_t {
    Button,
    Checkbox,
    Radio,
    TextField,
    MenuList,
    SliderTrackHorizontal,
    SliderTrackVertical,
    SliderThumbHorizontal,
    SliderThumbVertical,
    ProgressBar,
};

// Draws the part as a Haiku application draws that control, into the
// context: BControlLook paints it into an offscreen bitmap (once per look and
// size, kept in a cache), which is drawn as an image. False when it cannot be
// (no app_server, turned off with SUMMIT_HAIKU_CONTROLS=0): the caller then
// draws Adwaita's. value: how far a slider's thumb is, or a progress bar's
// progress, from 0 to 1.
bool paintControlLookHaiku(GraphicsContext&, ControlLookPartHaiku, const FloatRect&, float deviceScaleFactor, const ControlStyle&, double value = 0);

// Draws what draw paints into a view (in device pixels: the rect it is
// given, and the colour around it to blend with) into the rect of the
// context, as an image cached under look (which must name everything the
// drawing depends on but the size). False as paintControlLookHaiku.
bool paintWithControlLookHaiku(GraphicsContext&, const FloatRect&, float deviceScaleFactor, const String& look,
    const Function<void(BView&, BRect, rgb_color background)>& draw);

// The native scroll bar width, including the last pixel of the Haiku view.
int classicScrollbarThicknessHaiku(int fallback);

// A system colour as a page with this colour scheme should have it: the dark
// variant for a page that asks for dark colours on a light system, and the
// other way round.
rgb_color systemColorHaiku(int which, bool dark);

} // namespace WebCore

#endif
