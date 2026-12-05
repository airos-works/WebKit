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
 * THIS SOFTWARE IS PROVIDED BY THE AUTHORS ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 */

// The Gamepad API on Haiku (Summit #142). Game controllers are read with
// BJoystick (/dev/joystick/...) on a polling thread in the UI process, which
// hands the values to the main run loop; UIGamepadProvider sends them to the
// focused page. A pad becomes visible to pages after a button press, as in
// other browsers.
//
// Controllers keep Haiku's axis and button order ("" mapping), except those
// with a known layout, which get the "standard" mapping.
//
// SUMMIT_GAMEPAD_MOCK=1 adds a pretend standard pad that moves its sticks and
// presses buttons in a loop, for testing without hardware.
// SUMMIT_GAMEPAD_TRACE=1 logs devices to stderr. SUMMIT_GAMEPAD=0 turns the
// provider off (navigator.getGamepads() stays empty).

#include "config.h"
#include "UIGamepadProvider.h"

#if ENABLE(GAMEPAD) && PLATFORM(HAIKU)

#include "WebPageProxy.h"
#include "WebViewPrivate.h"
#include <Joystick.h>
#include <OS.h>
#include <String.h>
#include <WebCore/GamepadProvider.h>
#include <WebCore/GamepadProviderClient.h>
#include <WebCore/PlatformGamepad.h>
#include <WebCore/SharedGamepadValue.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#include <wtf/MonotonicTime.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/Vector.h>
#include <wtf/text/MakeString.h>

namespace WebKit {
using namespace WebCore;

namespace {

bool envIs(const char* name, const char* value)
{
    const char* set = std::getenv(name);
    return set && !std::strcmp(set, value);
}

#define GAMEPAD_TRACE(...) do { if (envIs("SUMMIT_GAMEPAD_TRACE", "1")) { std::fprintf(stderr, "Summit gamepad: " __VA_ARGS__); std::fputc('\n', stderr); } } while (0)

// One controller as the polling thread last read it.
struct PadState {
    String key; // device path, or "mock"
    String name;
    bool standard { false };
    Vector<double> axes;
    Vector<double> buttons;
};

// Buttons of a hat, as the d-pad of the standard mapping (up, down, left,
// right), from Haiku's hat value (0 centred, 1 up, then clockwise to 8).
void hatToDirections(uint8 hat, bool& up, bool& down, bool& left, bool& right)
{
    up = hat == 1 || hat == 2 || hat == 8;
    right = hat >= 2 && hat <= 4;
    down = hat >= 4 && hat <= 6;
    left = hat >= 6 && hat <= 8;
}

class HaikuGamepad final : public PlatformGamepad {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(HaikuGamepad);
public:
    HaikuGamepad(unsigned index, const PadState& state)
        : PlatformGamepad(index)
        , m_key(state.key)
    {
        m_id = state.name;
        m_mapping = state.standard ? "standard"_s : String(emptyString());
        m_connectTime = m_lastUpdateTime = MonotonicTime::now();
        m_axes.reserveInitialCapacity(state.axes.size());
        for (double value : state.axes)
            m_axes.append(SharedGamepadValue(value));
        m_buttons.reserveInitialCapacity(state.buttons.size());
        for (double value : state.buttons)
            m_buttons.append(SharedGamepadValue(value));
    }

    const String& key() const { return m_key; }
    const Vector<SharedGamepadValue>& axisValues() const final { return m_axes; }
    const Vector<SharedGamepadValue>& buttonValues() const final { return m_buttons; }
    ASCIILiteral source() const final { return "Haiku"_s; }

    // Returns whether a button went down (which makes pads visible).
    bool update(const PadState& state)
    {
        bool pressed = false;
        for (size_t i = 0; i < m_axes.size() && i < state.axes.size(); ++i)
            m_axes[i].setValue(state.axes[i]);
        for (size_t i = 0; i < m_buttons.size() && i < state.buttons.size(); ++i) {
            if (state.buttons[i] > 0.5 && m_buttons[i].value() <= 0.5)
                pressed = true;
            m_buttons[i].setValue(state.buttons[i]);
        }
        m_lastUpdateTime = MonotonicTime::now();
        return pressed;
    }

private:
    String m_key;
    Vector<SharedGamepadValue> m_axes;
    Vector<SharedGamepadValue> m_buttons;
};

// Polls the controllers and posts what changed to the main run loop.
class GamepadProviderHaiku final : public GamepadProvider {
public:
    static GamepadProviderHaiku& singleton()
    {
        static NeverDestroyed<GamepadProviderHaiku> provider;
        return provider;
    }

    void startMonitoringGamepads(GamepadProviderClient& client) final
    {
        bool first = m_clients.isEmptyIgnoringNullReferences();
        m_clients.add(client);
        GAMEPAD_TRACE("monitoring starts%s", first ? "" : " (again)");
        if (first)
            startPolling();
    }

    void stopMonitoringGamepads(GamepadProviderClient& client) final
    {
        if (m_clients.remove(client) && m_clients.isEmptyIgnoringNullReferences()) {
            stopPolling();
            m_gamepads.clear();
            m_gamepadVector.clear();
        }
    }

    const Vector<WeakPtr<PlatformGamepad>>& platformGamepads() final { return m_gamepadVector; }

    void playEffect(unsigned, const String&, GamepadHapticEffectType, const GamepadEffectParameters&, CompletionHandler<void(bool)>&& completion) final
    {
        // BJoystick has no output path (rumble): airos-works/haiku#53.
        completion(false);
    }

    void stopEffects(unsigned, const String&, CompletionHandler<void()>&& completion) final { completion(); }

private:
    friend class NeverDestroyed<GamepadProviderHaiku>;
    GamepadProviderHaiku() = default;

    struct Shared : ThreadSafeRefCounted<Shared> {
        std::atomic<bool> running { true };
        std::mutex lock;
        Vector<PadState> pads;
        bool posted { false };
    };

    void startPolling()
    {
        if (envIs("SUMMIT_GAMEPAD", "0"))
            return;
        m_shared = adoptRef(*new Shared);
        std::thread(pollThread, Ref { *m_shared }).detach();
    }

    void stopPolling()
    {
        if (m_shared)
            m_shared->running = false;
        m_shared = nullptr;
    }

    static void readMock(PadState& pad, double seconds)
    {
        pad.key = "mock"_s;
        pad.name = "Summit Mock Gamepad (STANDARD GAMEPAD Vendor: 0000 Product: 0000)"_s;
        pad.standard = true;
        pad.axes = { std::sin(seconds), std::cos(seconds), std::sin(seconds / 2), 0 };
        pad.buttons.fill(0, 17);
        // Button 0 (A) is down for the first half of every second second.
        double phase = std::fmod(seconds, 2.0);
        pad.buttons[0] = phase < 0.5 ? 1 : 0;
        pad.buttons[7] = std::fabs(std::sin(seconds)); // right trigger, analog
    }

    struct OpenDevice {
        String key;
        std::unique_ptr<BJoystick> joystick;
        String name;
        int32 axes { 0 };
        int32 hats { 0 };
        int32 buttons { 0 };
        bool standard { false };
    };

    static bool readDevice(OpenDevice& device, PadState& pad)
    {
        if (device.joystick->Update() != B_OK)
            return false;
        pad.key = device.key;
        pad.name = device.name;
        pad.standard = device.standard;
        std::vector<int16> axes(std::max<int32>(device.axes, 1), 0);
        std::vector<uint8> hats(std::max<int32>(device.hats, 1), 0);
        std::unique_ptr<bool[]> buttons(new bool[std::max<int32>(device.buttons, 1)]());
        if (device.axes)
            device.joystick->GetAxisValues(axes.data());
        if (device.hats)
            device.joystick->GetHatValues(hats.data());
        if (device.buttons)
            device.joystick->GetButtonValues(buttons.get());
        pad.axes.clear();
        pad.buttons.clear();
        for (int32 i = 0; i < device.axes; ++i)
            pad.axes.append(std::clamp(axes[i] / 32767.0, -1.0, 1.0));
        for (int32 i = 0; i < device.buttons; ++i)
            pad.buttons.append(buttons[i] ? 1 : 0);
        // Hats: as two more axes ("" mapping), or the d-pad buttons 12-15 of
        // the standard mapping.
        for (int32 i = 0; i < device.hats; ++i) {
            bool up, down, left, right;
            hatToDirections(hats[i], up, down, left, right);
            if (device.standard && !i) {
                while (pad.buttons.size() < 16)
                    pad.buttons.append(0);
                pad.buttons[12] = up; pad.buttons[13] = down; pad.buttons[14] = left; pad.buttons[15] = right;
            } else {
                pad.axes.append(right ? 1 : left ? -1 : 0);
                pad.axes.append(down ? 1 : up ? -1 : 0);
            }
        }
        return true;
    }

    // Known layouts that Haiku reports in the standard order: the Xbox 360
    // controller (usb_hid builds its report descriptor, QuirkyDevices.cpp)
    // has A, B, X, Y, LB, RB, Back, Start, LS, RS, Guide and the left/right
    // sticks then the triggers as axes.
    static bool isStandardLayout(const BString& name)
    {
        return name.IFindFirst("xbox 360") >= 0 || name.IFindFirst("x-box 360") >= 0;
    }

    static void pollThread(Ref<Shared> shared)
    {
        Vector<OpenDevice> devices;
        bool mock = envIs("SUMMIT_GAMEPAD_MOCK", "1");
        bigtime_t nextScan = 0;
        auto start = MonotonicTime::now();
        while (shared->running) {
            bigtime_t now = system_time();
            if (now >= nextScan) {
                nextScan = now + 2000000;
                BJoystick scanner;
                int32 count = scanner.CountDevices();
                for (int32 i = 0; i < count; ++i) {
                    char name[B_OS_NAME_LENGTH];
                    if (scanner.GetDeviceName(i, name, sizeof(name)) != B_OK)
                        continue;
                    String key = String::fromUTF8(name);
                    if (devices.containsIf([&](auto& device) { return device.key == key; }))
                        continue;
                    auto joystick = std::make_unique<BJoystick>();
                    if (joystick->Open(name, true) < B_OK)
                        continue;
                    OpenDevice device;
                    BString controller;
                    joystick->GetControllerName(&controller);
                    device.standard = isStandardLayout(controller);
                    device.axes = std::max<int32>(0, joystick->CountAxes());
                    device.hats = std::max<int32>(0, joystick->CountHats());
                    device.buttons = std::max<int32>(0, joystick->CountButtons());
                    String label = controller.Length() ? String::fromUTF8(controller.String()) : key;
                    device.name = device.standard ? makeString(label, " (STANDARD GAMEPAD)"_s) : label;
                    device.key = key;
                    device.joystick = WTF::move(joystick);
                    GAMEPAD_TRACE("%s: '%s', %d axes, %d hats, %d buttons%s", name, controller.String(),
                        static_cast<int>(device.axes), static_cast<int>(device.hats), static_cast<int>(device.buttons), device.standard ? ", standard" : "");
                    devices.append(WTF::move(device));
                }
            }
            Vector<PadState> pads;
            for (size_t i = 0; i < devices.size();) {
                PadState pad;
                if (readDevice(devices[i], pad)) {
                    pads.append(WTF::move(pad));
                    ++i;
                } else {
                    GAMEPAD_TRACE("%s is gone", makeUTF8CString(devices[i].key).data());
                    devices.removeAt(i);
                }
            }
            if (mock) {
                PadState pad;
                readMock(pad, (MonotonicTime::now() - start).seconds());
                pads.append(WTF::move(pad));
            }
            bool post = false;
            {
                std::lock_guard lock(shared->lock);
                bool changed = pads.size() != shared->pads.size();
                for (size_t i = 0; !changed && i < pads.size(); ++i)
                    changed = pads[i].key != shared->pads[i].key || pads[i].axes != shared->pads[i].axes || pads[i].buttons != shared->pads[i].buttons;
                if (changed) {
                    shared->pads = WTF::move(pads);
                    if (!shared->posted)
                        post = shared->posted = true;
                }
            }
            if (post) {
                RunLoop::mainSingleton().dispatch([shared] {
                    if (shared->running)
                        singleton().apply(shared.get());
                });
            }
            snooze(8000);
        }
    }

    void apply(Shared& shared)
    {
        Vector<PadState> pads;
        {
            std::lock_guard lock(shared.lock);
            pads = shared.pads;
            shared.posted = false;
        }
        // Gone pads.
        for (size_t i = 0; i < m_gamepads.size();) {
            auto& gamepad = m_gamepads[i];
            if (pads.containsIf([&](auto& pad) { return pad.key == gamepad->key(); })) {
                ++i;
                continue;
            }
            std::unique_ptr<HaikuGamepad> removed = WTF::move(gamepad);
            m_gamepads.removeAt(i);
            if (removed->index() < m_gamepadVector.size())
                m_gamepadVector[removed->index()] = nullptr;
            for (Ref client : m_clients)
                client->platformGamepadDisconnected(*removed);
        }
        bool input = false;
        bool pressed = false;
        for (auto& pad : pads) {
            auto found = m_gamepads.findIf([&](auto& gamepad) { return gamepad->key() == pad.key; });
            if (found != notFound) {
                pressed |= m_gamepads[found]->update(pad);
                input = true;
                continue;
            }
            unsigned index = 0;
            while (index < m_gamepadVector.size() && m_gamepadVector[index])
                ++index;
            auto gamepad = makeUnique<HaikuGamepad>(index, pad);
            if (m_gamepadVector.size() <= index)
                m_gamepadVector.grow(index + 1);
            m_gamepadVector[index] = gamepad.get();
            HaikuGamepad& added = *gamepad;
            m_gamepads.append(WTF::move(gamepad));
            for (Ref client : m_clients)
                client->platformGamepadConnected(added, EventMakesGamepadsVisible::No);
        }
        if (input) {
            if (pressed)
                setShouldMakeGamepadsVisibile();
            dispatchPlatformGamepadInputActivity();
        }
    }

    Vector<std::unique_ptr<HaikuGamepad>> m_gamepads;
    Vector<WeakPtr<PlatformGamepad>> m_gamepadVector;
    RefPtr<Shared> m_shared;
};

} // namespace

void UIGamepadProvider::platformSetDefaultGamepadProvider()
{
    GamepadProvider::setSharedProvider(GamepadProviderHaiku::singleton());
}

WebPageProxy* UIGamepadProvider::platformWebPageProxyForGamepadInput()
{
    return focusedWebPageForInputHaiku();
}

void UIGamepadProvider::platformStopMonitoringInput()
{
}

void UIGamepadProvider::platformStartMonitoringInput()
{
}

} // namespace WebKit

#endif // ENABLE(GAMEPAD) && PLATFORM(HAIKU)
