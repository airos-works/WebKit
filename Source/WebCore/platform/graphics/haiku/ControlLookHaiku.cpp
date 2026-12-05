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

#include "config.h"
#include "ControlLookHaiku.h"

#if PLATFORM(HAIKU) && USE(SKIA)

#include "ControlStyle.h"
#include "FloatRect.h"
#include "GraphicsContext.h"
#include "NativeImage.h"
#include <Application.h>
#include <Bitmap.h>
#include <ControlLook.h>
#include <View.h>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <private/interface/DefaultColors.h>
#include <wtf/HashMap.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/Vector.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringHash.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <skia/core/SkData.h>
#include <skia/core/SkImage.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END

namespace WebCore {

// The largest control drawn, in device pixels: bigger ones (a text area
// filling the page) are left to Adwaita.
static constexpr int maximumWidth = 4096;
static constexpr int maximumHeight = 1024;
// Looks kept; when full, the cache starts again.
static constexpr unsigned maximumCachedLooks = 512;

static bool controlLookEnabled()
{
    static const bool enabled = [] {
        const char* value = getenv("SUMMIT_HAIKU_CONTROLS");
        return !value || strcmp(value, "0");
    }();
    return enabled && be_app && be_control_look;
}

int classicScrollbarThicknessHaiku(int fallback)
{
    if (!controlLookEnabled())
        return fallback;
    // BControlLook reports the BRect width of the bar. Its right edge is inclusive.
    auto width = be_control_look->GetScrollBarWidth();
    return width > 0 ? static_cast<int>(std::ceil(width)) + 1 : fallback;
}

static rgb_color systemColor(color_which which, bool dark)
{
    bool systemIsDark = ui_color(B_DOCUMENT_BACKGROUND_COLOR).Brightness() < 127;
    if (dark != systemIsDark)
        return BPrivate::GetSystemColor(which, dark);
    return ui_color(which);
}

static uint32 flagsFor(ControlLookPartHaiku part, const ControlStyle& style)
{
    uint32 flags = BControlLook::B_BLEND_FRAME;
    auto states = style.states;
    if (!states.contains(ControlStyle::State::Enabled))
        flags |= BControlLook::B_DISABLED;
    // As Adwaita's: the page's focused control, whether its window is
    // active or not.
    if (states.contains(ControlStyle::State::Focused))
        flags |= BControlLook::B_FOCUSED;
    if (states.contains(ControlStyle::State::Hovered))
        flags |= BControlLook::B_HOVER;
    switch (part) {
    case ControlLookPartHaiku::Button:
        if (states.contains(ControlStyle::State::Pressed))
            flags |= BControlLook::B_ACTIVATED;
        if (states.contains(ControlStyle::State::Default))
            flags |= BControlLook::B_DEFAULT_BUTTON;
        break;
    case ControlLookPartHaiku::Checkbox:
    case ControlLookPartHaiku::Radio:
        if (states.contains(ControlStyle::State::Indeterminate))
            flags |= BControlLook::B_PARTIALLY_ACTIVATED;
        else if (states.contains(ControlStyle::State::Checked))
            flags |= BControlLook::B_ACTIVATED;
        if (states.contains(ControlStyle::State::Pressed))
            flags |= BControlLook::B_CLICKED;
        break;
    case ControlLookPartHaiku::MenuList:
        if (states.contains(ControlStyle::State::Pressed))
            flags |= BControlLook::B_ACTIVATED;
        break;
    case ControlLookPartHaiku::TextField:
        if (states.contains(ControlStyle::State::ReadOnly))
            flags |= BControlLook::B_DISABLED;
        break;
    case ControlLookPartHaiku::SliderThumbHorizontal:
    case ControlLookPartHaiku::SliderThumbVertical:
        if (states.contains(ControlStyle::State::Pressed))
            flags |= BControlLook::B_ACTIVATED;
        break;
    case ControlLookPartHaiku::SliderTrackHorizontal:
    case ControlLookPartHaiku::SliderTrackVertical:
    case ControlLookPartHaiku::ProgressBar:
        break;
    }
    return flags;
}

// An offscreen bitmap app_server draws BControlLook's controls into, grown as
// larger ones come.
class ControlLookSurfaceHaiku {
public:
    bool ensure(int width, int height)
    {
        if (m_bitmap && width <= m_width && height <= m_height)
            return true;
        width = std::max(width, m_width);
        height = std::max(height, m_height);
        auto bitmap = std::make_unique<BBitmap>(BRect(0, 0, width - 1, height - 1), B_BITMAP_ACCEPTS_VIEWS, B_RGBA32);
        if (bitmap->InitCheck() != B_OK)
            return false;
        auto* view = new BView(bitmap->Bounds(), "control look", B_FOLLOW_NONE, B_WILL_DRAW);
        bitmap->AddChild(view);
        m_bitmap = WTF::move(bitmap);
        m_view = view;
        m_width = width;
        m_height = height;
        return true;
    }

    BBitmap& bitmap() { return *m_bitmap; }
    BView& view() { return *m_view; }

private:
    std::unique_ptr<BBitmap> m_bitmap;
    BView* m_view { nullptr };
    int m_width { 0 };
    int m_height { 0 };
};

static ControlLookSurfaceHaiku& surface()
{
    static NeverDestroyed<ControlLookSurfaceHaiku> surface;
    return surface;
}

// A slider's bar is this thin (as Adwaita's track), across the middle of
// its box, in CSS pixels.
static constexpr float sliderBarThickness = 6;

static void drawPart(BView& view, ControlLookPartHaiku part, BRect rect, uint32 flags, bool dark, rgb_color background, double value, float scale)
{
    rgb_color base = systemColor(B_CONTROL_BACKGROUND_COLOR, dark);
    switch (part) {
    case ControlLookPartHaiku::Button:
        be_control_look->DrawButtonFrame(&view, rect, rect, base, background, flags);
        be_control_look->DrawButtonBackground(&view, rect, rect, base, flags);
        break;
    case ControlLookPartHaiku::Checkbox:
        be_control_look->DrawCheckBox(&view, rect, rect, base, flags);
        break;
    case ControlLookPartHaiku::Radio:
        be_control_look->DrawRadioButton(&view, rect, rect, base, flags);
        break;
    case ControlLookPartHaiku::TextField: {
        // As BTextControl: the border on the panel colour, then the text
        // view's document colour inside it.
        BRect inside = rect;
        be_control_look->DrawTextControlBorder(&view, inside, rect, systemColor(B_PANEL_BACKGROUND_COLOR, dark), flags);
        view.SetHighColor(systemColor(B_DOCUMENT_BACKGROUND_COLOR, dark));
        view.FillRect(inside);
        break;
    }
    case ControlLookPartHaiku::MenuList:
        be_control_look->DrawMenuFieldFrame(&view, rect, rect, base, background, flags);
        be_control_look->DrawMenuFieldBackground(&view, rect, rect, base, true, flags);
        break;
    case ControlLookPartHaiku::SliderTrackHorizontal:
    case ControlLookPartHaiku::SliderTrackVertical: {
        // As BSlider's bar, filled up to the thumb as one that uses a fill
        // colour.
        bool horizontal = part == ControlLookPartHaiku::SliderTrackHorizontal;
        float thickness = std::round(sliderBarThickness * scale);
        BRect bar = rect;
        if (horizontal) {
            bar.top = std::floor((rect.top + rect.bottom - thickness) / 2);
            bar.bottom = bar.top + thickness - 1;
        } else {
            bar.left = std::floor((rect.left + rect.right - thickness) / 2);
            bar.right = bar.left + thickness - 1;
        }
        rgb_color barColor = tint_color(systemColor(B_PANEL_BACKGROUND_COLOR, dark), B_DARKEN_4_TINT);
        rgb_color fillColor = systemColor(B_CONTROL_HIGHLIGHT_COLOR, dark);
        // A vertical one fills from the bottom.
        float position = horizontal ? value : 1 - value;
        be_control_look->DrawSliderBar(&view, bar, rect, base, horizontal ? fillColor : barColor, horizontal ? barColor : fillColor,
            position, flags, horizontal ? B_HORIZONTAL : B_VERTICAL);
        break;
    }
    case ControlLookPartHaiku::SliderThumbHorizontal:
    case ControlLookPartHaiku::SliderThumbVertical:
        be_control_look->DrawSliderThumb(&view, rect, rect, base, flags,
            part == ControlLookPartHaiku::SliderThumbHorizontal ? B_HORIZONTAL : B_VERTICAL);
        break;
    case ControlLookPartHaiku::ProgressBar:
        // As BStatusBar's.
        be_control_look->DrawStatusBar(&view, rect, rect, systemColor(B_PANEL_BACKGROUND_COLOR, dark),
            systemColor(B_STATUS_BAR_COLOR, dark), rect.left + rect.Width() * value);
        break;
    }
}

rgb_color systemColorHaiku(int which, bool dark)
{
    return systemColor(static_cast<color_which>(which), dark);
}

// An image of width × height device pixels of what draw paints: drawn once
// on black and once on white, which gives each pixel's coverage whatever
// app_server blends, and the colour over black is the premultiplied colour.
static RefPtr<NativeImage> render(int width, int height, const Function<void(BView&, BRect, rgb_color)>& draw)
{
    auto& target = surface();
    if (!target.ensure(width, height))
        return nullptr;
    BBitmap& bitmap = target.bitmap();
    BView& view = target.view();
    const size_t rowBytes = width * 4;
    Vector<uint8_t> overBlack(rowBytes * height), overWhite(rowBytes * height);
    for (int pass = 0; pass < 2; ++pass) {
        rgb_color background = pass ? make_color(255, 255, 255) : make_color(0, 0, 0);
        if (!bitmap.Lock())
            return nullptr;
        view.SetDrawingMode(B_OP_COPY);
        view.SetHighColor(background);
        view.FillRect(BRect(0, 0, width - 1, height - 1));
        view.SetLowColor(background);
        view.PushState();
        // In device pixels, as Haiku draws its controls larger with a larger
        // font: the frames stay one pixel wide (scaling the view instead
        // breaks BControlLook's check marks).
        draw(view, BRect(0, 0, width - 1, height - 1), background);
        view.PopState();
        view.Sync();
        auto* bits = static_cast<const uint8_t*>(bitmap.Bits());
        auto& pixels = pass ? overWhite : overBlack;
        for (int y = 0; y < height; ++y)
            memcpy(pixels.mutableSpan().data() + y * rowBytes, bits + y * bitmap.BytesPerRow(), rowBytes);
        bitmap.Unlock();
    }
    // B_RGBA32 is B, G, R, A in memory, as Skia's BGRA.
    auto data = SkData::MakeUninitialized(rowBytes * height);
    auto* out = static_cast<uint8_t*>(data->writable_data());
    for (size_t i = 0; i < rowBytes * height; i += 4) {
        int spread = (overWhite[i] - overBlack[i]) + (overWhite[i + 1] - overBlack[i + 1]) + (overWhite[i + 2] - overBlack[i + 2]);
        int alpha = std::clamp(255 - spread / 3, 0, 255);
        for (int c = 0; c < 3; ++c)
            out[i + c] = std::min<int>(overBlack[i + c], alpha);
        out[i + 3] = alpha;
    }
    auto info = SkImageInfo::Make(width, height, kBGRA_8888_SkColorType, kPremul_SkAlphaType);
    return NativeImage::create(SkImages::RasterFromData(info, WTF::move(data), rowBytes));
}

bool paintWithControlLookHaiku(GraphicsContext& context, const FloatRect& rect, float deviceScaleFactor, const String& look,
    const Function<void(BView&, BRect, rgb_color)>& draw)
{
    if (!controlLookEnabled() || rect.isEmpty() || context.paintingDisabled())
        return false;
    float scale = std::max(1.f, deviceScaleFactor);
    // Whole CSS pixels, so that the control's edges stay sharp.
    FloatSize size(std::max(1.f, std::round(rect.width())), std::max(1.f, std::round(rect.height())));
    int width = static_cast<int>(std::ceil(size.width() * scale));
    int height = static_cast<int>(std::ceil(size.height() * scale));
    if (width > maximumWidth || height > maximumHeight)
        return false;
    auto key = makeString(look, ':', width, 'x', height);
    static NeverDestroyed<HashMap<String, RefPtr<NativeImage>>> looks;
    RefPtr<NativeImage> image;
    if (auto found = looks->find(key); found != looks->end())
        image = found->value;
    else {
        image = render(width, height, draw);
        if (!image)
            return false;
        if (looks->size() >= maximumCachedLooks)
            looks->clear();
        looks->add(key, image);
    }
    context.drawNativeImage(*image, FloatRect(rect.location(), size), FloatRect(0, 0, width, height));
    return true;
}

bool paintControlLookHaiku(GraphicsContext& context, ControlLookPartHaiku part, const FloatRect& rect, float deviceScaleFactor, const ControlStyle& style, double value)
{
    value = std::clamp(value, 0.0, 1.0);
    // A check box or radio button is square, in the middle of its box.
    FloatRect box = rect;
    if (part == ControlLookPartHaiku::Checkbox || part == ControlLookPartHaiku::Radio) {
        float side = std::min(box.width(), box.height());
        box = FloatRect(box.x() + (box.width() - side) / 2, box.y() + (box.height() - side) / 2, side, side);
    }
    bool dark = style.states.contains(ControlStyle::State::DarkAppearance);
    uint32 flags = flagsFor(part, style);
    // The system colours are part of the look: a change of them in
    // Appearance makes new ones.
    auto colorKey = [&](color_which which) {
        auto color = systemColor(which, dark);
        return (static_cast<unsigned>(color.red) << 16) | (static_cast<unsigned>(color.green) << 8) | color.blue;
    };
    auto look = makeString("control:"_s, static_cast<unsigned>(part), ':', flags, ':', dark ? 'd' : 'l', ':',
        colorKey(B_CONTROL_BACKGROUND_COLOR), ':', colorKey(B_DOCUMENT_BACKGROUND_COLOR), ':', colorKey(B_CONTROL_MARK_COLOR), ':',
        colorKey(B_PANEL_BACKGROUND_COLOR), ':', colorKey(B_CONTROL_HIGHLIGHT_COLOR), ':', colorKey(B_STATUS_BAR_COLOR), ':',
        // The value to a thousandth: a different fill is a different look.
        static_cast<unsigned>(std::round(value * 1000)));
    float scale = std::max(1.f, deviceScaleFactor);
    return paintWithControlLookHaiku(context, box, deviceScaleFactor, look, [&](BView& view, BRect bounds, rgb_color background) {
        drawPart(view, part, bounds, flags, dark, background, value, scale);
    });
}

} // namespace WebCore

#endif
