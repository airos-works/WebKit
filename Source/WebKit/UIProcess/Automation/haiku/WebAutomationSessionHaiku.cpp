/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "WebAutomationSession.h"

#include "NativeWebKeyboardEvent.h"
#include "NativeWebMouseEvent.h"
#include "NativeWebWheelEvent.h"
#include "WebPageProxy.h"
#include "WebViewPrivate.h"
#include <Bitmap.h>
#include <InterfaceDefs.h>
#include <View.h>
#include <Message.h>
#include <OS.h>
#include <WebCore/Scrollbar.h>
#include <wtf/HashMap.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/text/Base64.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <skia/core/SkData.h>
#include <skia/core/SkImage.h>
#include <skia/core/SkPixmap.h>
#include <skia/encode/SkPngEncoder.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END
#include <cstdlib>
#include <string>
#include <string_view>

// WebDriver's simulated input as the BMessages a BWebKitView passes on
// (viewInputHaiku): the same NativeWebMouseEvent / NativeWebKeyboardEvent
// conversions as real input, without a native window in between.

namespace WebKit {
using namespace WebCore;

// WebDriver's Take Screenshot (#186): the frame presented to the page's view,
// composited layers included (view transition snapshots, video, canvas, 3D
// transforms), as Cocoa, GTK and WPE take it from what is on screen. Painting
// the page again in the web process (the default) left them out.
static std::optional<String> base64PNGOfFrameHaiku(const BitmapPresenterHaiku::Frame& frame)
{
    const BBitmap& bitmap = *frame.image;
    const BRect bounds = bitmap.Bounds();
    const int width = bounds.IntegerWidth() + 1;
    const int height = bounds.IntegerHeight() + 1;
    if (width <= 0 || height <= 0 || (bitmap.ColorSpace() != B_RGB32 && bitmap.ColorSpace() != B_RGBA32))
        return std::nullopt;
    // The frame is opaque: B_RGB32's fourth byte is not alpha.
    const SkPixmap pixels(SkImageInfo::Make(width, height, kBGRA_8888_SkColorType, kOpaque_SkAlphaType), bitmap.Bits(), bitmap.BytesPerRow());
    auto data = SkPngEncoder::Encode(pixels, { });
    if (!data)
        return std::nullopt;
    return base64EncodeToString(data->byteSpan());
}

// After the next presentation update, the frame the view settles on: a
// presentation update is reported before its frame reaches the view, and one
// update can bring more than one frame (a view transition's first frames), so
// the frame is taken once no newer one has come for 45 ms (at most 400 ms in
// all; an animated page never settles). A page that did not change presents
// nothing new: its frame is taken after 150 ms. Null when the view has no
// frame at all.
static void awaitPresentedFrameHaiku(WeakPtr<WebPageProxy> weakPage, uint64_t shown, uint64_t last, unsigned stable, unsigned attempt, CompletionHandler<void(std::optional<String>&&)>&& completion)
{
    constexpr auto interval = 15_ms;
    constexpr unsigned settled = 3, unchanged = 10, limit = 27;
    RefPtr page = weakPage.get();
    auto frame = page ? presentedFrameForPageHaiku(*page) : nullptr;
    const uint64_t current = frame ? frame->identifier : 0;
    stable = current == last ? stable + 1 : 0;
    const bool done = !frame || attempt >= limit || (current != shown ? stable >= settled : attempt >= unchanged);
    if (!done) {
        RunLoop::mainSingleton().dispatchAfter(interval, [weakPage = WTF::move(weakPage), shown, current, stable, attempt, completion = WTF::move(completion)]() mutable {
            awaitPresentedFrameHaiku(WTF::move(weakPage), shown, current, stable, attempt + 1, WTF::move(completion));
        });
        return;
    }
    completion(frame && frame->image ? base64PNGOfFrameHaiku(*frame) : std::nullopt);
}

void presentedFrameScreenshotHaiku(WebPageProxy& page, CompletionHandler<void(std::optional<String>&&)>&& completion)
{
    auto before = presentedFrameForPageHaiku(page);
    const uint64_t shown = before ? before->identifier : 0;
    // Request a paint of the current document. A presentation notification alone
    // can arrive while the view still holds a frame from the preceding page.
    page.updateRenderingWithForcedRepaint([weakPage = WeakPtr { page }, shown, completion = WTF::move(completion)]() mutable {
        awaitPresentedFrameHaiku(WTF::move(weakPage), shown, shown, 0, 0, WTF::move(completion));
    });
}

#if ENABLE(WEBDRIVER_MOUSE_INTERACTIONS)

static uint32 nativeModifiersHaiku(OptionSet<WebEventModifier> modifiers)
{
    // As NativeWebEventsHaiku.cpp maps them: the native Command key gives web
    // Control, the native Control key web Alt, Option web Meta.
    uint32 native = 0;
    if (modifiers.contains(WebEventModifier::ShiftKey))
        native |= B_SHIFT_KEY | B_LEFT_SHIFT_KEY;
    if (modifiers.contains(WebEventModifier::ControlKey))
        native |= B_COMMAND_KEY | B_LEFT_COMMAND_KEY;
    if (modifiers.contains(WebEventModifier::AltKey))
        native |= B_CONTROL_KEY | B_LEFT_CONTROL_KEY;
    if (modifiers.contains(WebEventModifier::MetaKey))
        native |= B_OPTION_KEY | B_LEFT_OPTION_KEY;
    return native;
}

static uint32 nativeButtonHaiku(MouseButton button)
{
    switch (button) {
    case MouseButton::Left:
        return B_PRIMARY_MOUSE_BUTTON;
    case MouseButton::Right:
        return B_SECONDARY_MOUSE_BUTTON;
    case MouseButton::Middle:
        return B_TERTIARY_MOUSE_BUTTON;
    case MouseButton::Back:
        return 8;
    case MouseButton::Forward:
        return 16;
    case MouseButton::None:
        break;
    }
    return 0;
}

// The buttons each page's simulated pointer holds down.
static HashMap<WebPageProxyIdentifier, uint32>& pressedButtonsHaiku()
{
    static NeverDestroyed<HashMap<WebPageProxyIdentifier, uint32>> buttons;
    return buttons;
}

static void sendMouseEventHaiku(WebPageProxy& page, uint32 what, uint32 buttons, uint32 previousButtons, int32 clicks, const IntPoint& location, uint32 modifiers, BPoint movement = { })
{
    BMessage message(what);
    message.AddInt64("when", system_time());
    message.AddPoint("where", BPoint(location.x(), location.y()));
    message.AddInt32("buttons", static_cast<int32>(buttons));
    message.AddInt32("modifiers", static_cast<int32>(modifiers));
    if (what != B_MOUSE_MOVED)
        message.AddInt32("clicks", clicks);
    BPoint position(location.x(), location.y());
    if (auto event = NativeWebMouseEvent::create(message, position, position, previousButtons, movement))
        page.handleMouseEvent(event.releaseNonNull());
}

// Haiku's double-click interval (Mouse preferences), for the click count of
// pointer actions; WebCore selects a word on a press with a count of 2.
static Seconds doubleClickIntervalHaiku()
{
    bigtime_t speed = 500000;
    if (get_click_speed(&speed) != B_OK || speed <= 0)
        speed = 500000;
    return Seconds::fromMicroseconds(speed);
}

void WebAutomationSession::platformSimulateMouseInteraction(WebPageProxy& page, MouseInteraction interaction, MouseButton button, const IntPoint& locationInView, OptionSet<WebEventModifier> keyModifiers, const String&)
{
    auto modifiers = nativeModifiersHaiku(keyModifiers);
    auto mask = nativeButtonHaiku(button);
    auto& pressed = pressedButtonsHaiku().add(page.identifier(), 0).iterator->value;

    auto down = [&](int32 count) {
        uint32 previous = pressed;
        pressed |= mask;
        sendMouseEventHaiku(page, B_MOUSE_DOWN, pressed, previous, count, locationInView, modifiers);
    };
    auto up = [&](int32 count) {
        uint32 previous = pressed;
        pressed &= ~mask;
        sendMouseEventHaiku(page, B_MOUSE_UP, pressed, previous, count, locationInView, modifiers);
    };

    switch (interaction) {
    case MouseInteraction::Move: {
        BPoint movement;
        if (m_lastPosition)
            movement = BPoint(locationInView.x() - m_lastPosition->x(), locationInView.y() - m_lastPosition->y());
        sendMouseEventHaiku(page, B_MOUSE_MOVED, pressed, pressed, 0, locationInView, modifiers, movement);
        break;
    }
    case MouseInteraction::Down:
        // A press with no button is the primary one, as in the GTK port.
        if (!mask)
            mask = B_PRIMARY_MOUSE_BUTTON;
        // Pointer actions press and release separately: count the clicks
        // here, so that two quick presses make a double click.
        updateClickCount(button == MouseButton::None ? MouseButton::Left : button, locationInView, doubleClickIntervalHaiku(), 16);
        down(std::max(1u, m_clickCount));
        break;
    case MouseInteraction::Up:
        // WebDriver's pointerUp action names no button (its pressed button is
        // gone by then): release what this pointer holds. Releasing nothing
        // gave the page a mouseup without a released button, so no pointerup
        // and no click followed (#177).
        if (!mask)
            mask = pressed ? pressed : B_PRIMARY_MOUSE_BUTTON;
        up(std::max(1u, m_clickCount));
        break;
    case MouseInteraction::SingleClick:
        if (!mask)
            mask = B_PRIMARY_MOUSE_BUTTON;
        down(1);
        up(1);
        break;
    case MouseInteraction::DoubleClick:
        if (!mask)
            mask = B_PRIMARY_MOUSE_BUTTON;
        down(1);
        up(1);
        down(2);
        up(2);
        break;
    }
    updateLastPosition(locationInView, 16);
}

#endif // ENABLE(WEBDRIVER_MOUSE_INTERACTIONS)

#if ENABLE(WEBDRIVER_WHEEL_INTERACTIONS)
// A wheel action (#180) is the B_MOUSE_WHEEL_CHANGED a mouse wheel sends, its
// pixels turned into notches with the scale NativeWebWheelEvent::create
// applies (NativeWebEventsHaiku.cpp, SUMMIT_WHEEL_PIXELS_PER_NOTCH), so the
// page scrolls by the action's delta, as a wheel scrolls it.
void WebAutomationSession::platformSimulateWheelInteraction(WebPageProxy& page, const IntPoint& locationInViewport, const IntSize& delta)
{
    static float pixelsPerNotch = [] {
        if (const char* value = std::getenv("SUMMIT_WHEEL_PIXELS_PER_NOTCH")) {
            float requested = std::strtof(value, nullptr);
            if (requested >= 10 && requested <= 400)
                return requested;
        }
        return 2.5f * Scrollbar::pixelsPerLineStep();
    }();
    BMessage message(B_MOUSE_WHEEL_CHANGED);
    message.AddInt64("when", system_time());
    message.AddFloat("be:wheel_delta_x", delta.width() / pixelsPerNotch);
    message.AddFloat("be:wheel_delta_y", delta.height() / pixelsPerNotch);
    message.AddInt32("modifiers", static_cast<int32>(modifiers()));
    BPoint position(locationInViewport.x(), locationInViewport.y());
    if (auto event = NativeWebWheelEvent::create(message, position, position))
        page.handleNativeWheelEvent(event.releaseNonNull());
}
#endif // ENABLE(WEBDRIVER_WHEEL_INTERACTIONS)

#if ENABLE(WEBDRIVER_MOUSE_INTERACTIONS)
// m_currentModifiers holds native Haiku modifier bits.
OptionSet<WebEventModifier> WebAutomationSession::platformWebModifiersFromRaw(WebPageProxy&, unsigned modifiers)
{
    OptionSet<WebEventModifier> webModifiers;
    if (modifiers & B_SHIFT_KEY)
        webModifiers.add(WebEventModifier::ShiftKey);
    if (modifiers & B_COMMAND_KEY)
        webModifiers.add(WebEventModifier::ControlKey);
    if (modifiers & B_CONTROL_KEY)
        webModifiers.add(WebEventModifier::AltKey);
    if (modifiers & B_OPTION_KEY)
        webModifiers.add(WebEventModifier::MetaKey);
    return webModifiers;
}
#endif

#if ENABLE(WEBDRIVER_KEYBOARD_INTERACTIONS)

struct NativeKeyHaiku {
    // The raw key of a PC keyboard (0: none), the bytes it types and the
    // modifier bits it holds while down.
    int32 key { 0 };
    std::string bytes;
    uint32 modifier { 0 };
};

static NativeKeyHaiku nativeKeyHaiku(VirtualKey key)
{
    auto typed = [](int32 raw, char byte) {
        char bytes[2] = { byte, 0 };
        return NativeKeyHaiku { raw, std::string(bytes), 0 };
    };
    auto function = [](int32 raw) {
        char bytes[2] = { B_FUNCTION_KEY, 0 };
        return NativeKeyHaiku { raw, std::string(bytes), 0 };
    };
    switch (key) {
    case VirtualKey::Shift:
        return { 0x4b, std::string(), static_cast<uint32>(B_SHIFT_KEY | B_LEFT_SHIFT_KEY) };
    case VirtualKey::ShiftRight:
        return { 0x56, std::string(), static_cast<uint32>(B_SHIFT_KEY | B_RIGHT_SHIFT_KEY) };
    // The key in the Alt position is Haiku's Command key: web Control.
    case VirtualKey::Control:
    case VirtualKey::Command:
        return { 0x5d, std::string(), static_cast<uint32>(B_COMMAND_KEY | B_LEFT_COMMAND_KEY) };
    case VirtualKey::ControlRight:
    case VirtualKey::CommandRight:
        return { 0x5f, std::string(), static_cast<uint32>(B_COMMAND_KEY | B_RIGHT_COMMAND_KEY) };
    case VirtualKey::Alternate:
        return { 0x5c, std::string(), static_cast<uint32>(B_CONTROL_KEY | B_LEFT_CONTROL_KEY) };
    case VirtualKey::AlternateRight:
        return { 0x60, std::string(), static_cast<uint32>(B_CONTROL_KEY | B_RIGHT_CONTROL_KEY) };
    case VirtualKey::Meta:
        return { 0x66, std::string(), static_cast<uint32>(B_OPTION_KEY | B_LEFT_OPTION_KEY) };
    case VirtualKey::MetaRight:
        return { 0x67, std::string(), static_cast<uint32>(B_OPTION_KEY | B_RIGHT_OPTION_KEY) };
    case VirtualKey::Backspace:
        return typed(0x1e, B_BACKSPACE);
    case VirtualKey::Tab:
        return typed(0x26, B_TAB);
    case VirtualKey::Enter:
    case VirtualKey::Return:
        return typed(0x47, B_ENTER);
    case VirtualKey::Escape:
    case VirtualKey::Cancel:
        return typed(0x01, B_ESCAPE);
    case VirtualKey::Space:
        return typed(0x5e, ' ');
    case VirtualKey::PageUp:
    case VirtualKey::PageUpRight:
        return typed(0x21, B_PAGE_UP);
    case VirtualKey::PageDown:
    case VirtualKey::PageDownRight:
        return typed(0x36, B_PAGE_DOWN);
    case VirtualKey::End:
    case VirtualKey::EndRight:
        return typed(0x35, B_END);
    case VirtualKey::Home:
    case VirtualKey::HomeRight:
        return typed(0x20, B_HOME);
    case VirtualKey::LeftArrow:
    case VirtualKey::LeftArrowRight:
        return typed(0x61, B_LEFT_ARROW);
    case VirtualKey::UpArrow:
    case VirtualKey::UpArrowRight:
        return typed(0x57, B_UP_ARROW);
    case VirtualKey::RightArrow:
    case VirtualKey::RightArrowRight:
        return typed(0x63, B_RIGHT_ARROW);
    case VirtualKey::DownArrow:
    case VirtualKey::DownArrowRight:
        return typed(0x62, B_DOWN_ARROW);
    case VirtualKey::Insert:
    case VirtualKey::InsertRight:
        return typed(0x1f, B_INSERT);
    case VirtualKey::Delete:
    case VirtualKey::DeleteRight:
        return typed(0x34, B_DELETE);
    case VirtualKey::Semicolon:
        return typed(0x41, ';');
    case VirtualKey::Equals:
        return typed(0x1d, '=');
    case VirtualKey::NumberPad0:
        return typed(0x64, '0');
    case VirtualKey::NumberPad1:
        return typed(0x58, '1');
    case VirtualKey::NumberPad2:
        return typed(0x59, '2');
    case VirtualKey::NumberPad3:
        return typed(0x5a, '3');
    case VirtualKey::NumberPad4:
        return typed(0x48, '4');
    case VirtualKey::NumberPad5:
        return typed(0x49, '5');
    case VirtualKey::NumberPad6:
        return typed(0x4a, '6');
    case VirtualKey::NumberPad7:
        return typed(0x37, '7');
    case VirtualKey::NumberPad8:
        return typed(0x38, '8');
    case VirtualKey::NumberPad9:
        return typed(0x39, '9');
    case VirtualKey::NumberPadMultiply:
        return typed(0x24, '*');
    case VirtualKey::NumberPadAdd:
        return typed(0x3a, '+');
    case VirtualKey::NumberPadSubtract:
        return typed(0x25, '-');
    case VirtualKey::NumberPadSeparator:
    case VirtualKey::NumberPadDecimal:
        return typed(0x65, '.');
    case VirtualKey::NumberPadDivide:
        return typed(0x23, '/');
    case VirtualKey::Function1:
        return function(B_F1_KEY);
    case VirtualKey::Function2:
        return function(B_F2_KEY);
    case VirtualKey::Function3:
        return function(B_F3_KEY);
    case VirtualKey::Function4:
        return function(B_F4_KEY);
    case VirtualKey::Function5:
        return function(B_F5_KEY);
    case VirtualKey::Function6:
        return function(B_F6_KEY);
    case VirtualKey::Function7:
        return function(B_F7_KEY);
    case VirtualKey::Function8:
        return function(B_F8_KEY);
    case VirtualKey::Function9:
        return function(B_F9_KEY);
    case VirtualKey::Function10:
        return function(B_F10_KEY);
    case VirtualKey::Function11:
        return function(B_F11_KEY);
    case VirtualKey::Function12:
        return function(B_F12_KEY);
    case VirtualKey::Help:
    case VirtualKey::Clear:
    case VirtualKey::Pause:
        break;
    }
    return NativeKeyHaiku { };
}

static void sendKeyEventHaiku(WebPageProxy& page, bool down, int32 key, const std::string& bytes, uint32 modifiers)
{
    BMessage message(down ? B_KEY_DOWN : B_KEY_UP);
    message.AddInt64("when", system_time());
    message.AddInt32("key", key);
    message.AddInt32("modifiers", static_cast<int32>(modifiers));
    message.AddString("bytes", bytes.c_str());
    if (bytes.length()) {
        message.AddInt8("byte", bytes.data()[0]);
        message.AddInt32("raw_char", static_cast<uint8_t>(bytes.data()[0]));
    }
    if (auto event = NativeWebKeyboardEvent::create(message))
        page.handleKeyboardEvent(event.releaseNonNull());
}

static NativeKeyHaiku nativeCharacterHaiku(std::string bytes, bool shifted)
{
    NativeKeyHaiku key { 0, WTF::move(bytes), 0 };
    if (key.bytes.size() != 1)
        return key;

    // WebDriver defines printable key codes using the unshifted and shifted
    // US keyboard rows. Haiku assigns consecutive scan codes within each row.
    static constexpr struct {
        int32 firstScanCode;
        std::string_view plain;
        std::string_view shifted;
    } rows[] {
        { 0x11, "`1234567890-=", "~!@#$%^&*()_+" },
        { 0x27, "qwertyuiop[]\\", "QWERTYUIOP{}|" },
        { 0x3c, "asdfghjkl;'", "ASDFGHJKL:\"" },
        { 0x4c, "zxcvbnm,./", "ZXCVBNM<>?" },
        { 0x5e, " ", " " }
    };
    for (const auto& row : rows) {
        auto index = row.plain.find(key.bytes[0]);
        if (index == std::string_view::npos)
            index = row.shifted.find(key.bytes[0]);
        if (index == std::string_view::npos)
            continue;
        key.key = row.firstScanCode + static_cast<int32>(index);
        if (shifted)
            key.bytes[0] = row.shifted[index];
        break;
    }
    return key;
}

void WebAutomationSession::platformSimulateKeyboardInteraction(WebPageProxy& page, KeyboardInteraction interaction, Variant<VirtualKey, CharKey>&& key)
{
    NativeKeyHaiku native;
    WTF::switchOn(key,
        [&](VirtualKey virtualKey) {
            native = nativeKeyHaiku(virtualKey);
        },
        [&](CharKey charKey) {
#if ENABLE(WEBDRIVER_KEYBOARD_GRAPHEME_CLUSTERS)
            native = nativeCharacterHaiku(makeUTF8CString(charKey).toStdString(), m_currentModifiers & B_SHIFT_KEY);
#else
            native = nativeCharacterHaiku(makeUTF8CString(String::fromCodePoint(charKey)).toStdString(), m_currentModifiers & B_SHIFT_KEY);
#endif
        });

    switch (interaction) {
    case KeyboardInteraction::KeyPress:
        m_currentModifiers |= native.modifier;
        sendKeyEventHaiku(page, true, native.key, native.bytes, m_currentModifiers);
        break;
    case KeyboardInteraction::KeyRelease:
        m_currentModifiers &= ~native.modifier;
        sendKeyEventHaiku(page, false, native.key, native.bytes, m_currentModifiers);
        break;
    case KeyboardInteraction::InsertByKey:
        sendKeyEventHaiku(page, true, native.key, native.bytes, m_currentModifiers | native.modifier);
        sendKeyEventHaiku(page, false, native.key, native.bytes, m_currentModifiers);
        break;
    }
}

void WebAutomationSession::platformSimulateKeySequence(WebPageProxy& page, const String& keySequence)
{
    // Element Send Keys: each character typed as a key down and up.
    for (char32_t character : StringView(keySequence).codePoints()) {
        auto key = nativeCharacterHaiku(makeUTF8CString(String::fromCodePoint(character)).toStdString(), m_currentModifiers & B_SHIFT_KEY);
        sendKeyEventHaiku(page, true, key.key, key.bytes, m_currentModifiers);
        sendKeyEventHaiku(page, false, key.key, key.bytes, m_currentModifiers);
    }
}

#endif // ENABLE(WEBDRIVER_KEYBOARD_INTERACTIONS)

} // namespace WebKit
