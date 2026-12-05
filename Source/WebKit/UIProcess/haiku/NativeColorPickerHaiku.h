/* Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#include <Button.h>
#include <ColorControl.h>
#include <GroupView.h>
#include <LayoutBuilder.h>
#include <Message.h>
#include <Messenger.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>
#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace WebKit {

// The window looper owns only native data. Its completion queues work for the
// WebKit loop; cancel never waits for the window or dereferences a raw view.
class NativeColorPickerHaiku final {
    enum : uint32 { changed = 'cpch', accept = 'cpok', update = 'cpup', swatch = 'cpsw' };
    struct Control {
        explicit Control(std::function<void(std::optional<rgb_color>)>&& callback)
            : complete(std::move(callback)) { }
        const std::function<void(std::optional<rgb_color>)> complete;
        std::atomic<bool> cancelled { false };
    };
    class Swatch final : public BButton {
    public:
        Swatch(rgb_color color, BMessage* message)
            : BButton("color-swatch", "", message), m_color(color)
        {
            SetExplicitSize(BSize(24, 24));
        }
        void Draw(BRect) override
        {
            auto bounds = Bounds();
            SetHighColor(ui_color(B_PANEL_TEXT_COLOR)); StrokeRect(bounds);
            bounds.InsetBy(2, 2);
            SetHighColor(m_color); FillRect(bounds);
        }
        void setColor(rgb_color color) { m_color = color; Invalidate(); }
    private:
        rgb_color m_color;
    };
    class Window final : public BWindow {
    public:
        Window(std::shared_ptr<Control> control, rgb_color initial, const std::vector<rgb_color>& suggestions, BRect anchor)
            : BWindow(BRect(0, 0, 360, 260), "Choose color — Summit", B_TITLED_WINDOW,
                B_ASYNCHRONOUS_CONTROLS | B_AUTO_UPDATE_SIZE_LIMITS | B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_CLOSE_ON_ESCAPE)
            , m_control(std::move(control))
        {
            m_picker = new BColorControl(B_ORIGIN, B_CELLS_32x8, 8, "color-picker", new BMessage(changed));
            m_picker->SetValue(initial);
            m_preview = new Swatch(initial, nullptr);
            m_preview->SetEnabled(false);
            auto* done = new BButton("color-done", "Done", new BMessage(accept));
            auto* cancel = new BButton("color-cancel", "Cancel", new BMessage(B_QUIT_REQUESTED));
            auto layout = BLayoutBuilder::Group<>(this, B_VERTICAL, 12).SetInsets(12);
            layout.Add(m_picker);
            if (!suggestions.empty()) {
                auto* colors = new BGroupView("suggested-colors", B_HORIZONTAL, 4);
                for (auto color : suggestions) {
                    auto* message = new BMessage(swatch);
                    message->AddData("color", B_RGB_COLOR_TYPE, &color, sizeof(color));
                    colors->AddChild(new Swatch(color, message));
                }
                layout.Add(colors);
            }
            layout.AddGroup(B_HORIZONTAL, 8).Add(m_preview).AddGlue().Add(cancel).Add(done).End();
            SetDefaultButton(done);
            Layout(true);
            auto screen = BScreen().Frame();
            MoveTo(std::clamp(anchor.left, screen.left, std::max(screen.left, screen.right - Bounds().Width())),
                std::clamp(anchor.bottom + 8, screen.top + 24, std::max(screen.top + 24, screen.bottom - Bounds().Height())));
        }
        bool QuitRequested() override { finish(std::nullopt); return true; }
        void MessageReceived(BMessage* message) override
        {
            if (message->what == accept) {
                finish(m_picker->ValueAsColor());
                PostMessage(B_QUIT_REQUESTED);
                return;
            }
            if (message->what == update || message->what == swatch) {
                const rgb_color* color = nullptr;
                ssize_t size = 0;
                if (message->FindData("color", B_RGB_COLOR_TYPE, reinterpret_cast<const void**>(&color), &size) == B_OK && size == sizeof(rgb_color))
                    m_picker->SetValue(*color);
                m_preview->setColor(m_picker->ValueAsColor());
                return;
            }
            if (message->what == changed) { m_preview->setColor(m_picker->ValueAsColor()); return; }
            BWindow::MessageReceived(message);
        }
    private:
        void finish(std::optional<rgb_color> color)
        {
            if (std::exchange(m_finished, true) || m_control->cancelled) return;
            m_control->complete(color);
        }
        const std::shared_ptr<Control> m_control;
        BColorControl* m_picker { nullptr };
        Swatch* m_preview { nullptr };
        bool m_finished { false };
    };
public:
    NativeColorPickerHaiku(rgb_color initial, const std::vector<rgb_color>& suggestions, BRect anchor,
        std::function<void(std::optional<rgb_color>)>&& completion)
        : m_control(std::make_shared<Control>(std::move(completion)))
    {
        auto* window = new Window(m_control, initial, suggestions, anchor);
        m_window = BMessenger(window);
        window->Show();
    }
    ~NativeColorPickerHaiku() { cancel(); }
    void cancel()
    {
        m_control->cancelled = true;
        BMessage message(B_QUIT_REQUESTED);
        m_window.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
    }
    void setColor(rgb_color color)
    {
        BMessage message(update);
        message.AddData("color", B_RGB_COLOR_TYPE, &color, sizeof(color));
        m_window.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
    }
private:
    const std::shared_ptr<Control> m_control;
    BMessenger m_window;
};
} // namespace WebKit
