/* Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include "DateTimeValueHaiku.h"
#include <Button.h>
#include <GroupView.h>
#include <LayoutBuilder.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <Message.h>
#include <Messenger.h>
#include <PopUpMenu.h>
#include <Screen.h>
#include <StringView.h>
#include <TextControl.h>
#include <TextView.h>
#include <Window.h>
#include <private/shared/CalendarView.h>
#include <atomic>
#include <cstdio>
#include <functional>
#include <memory>
#include <utility>

namespace WebKit {
class NativeDateTimePickerHaiku final {
    using Type = DateTimeValueHaiku::Type;
    enum : uint32 { changed = 'dtch', selected = 'dtsl', accept = 'dtok', clear = 'dtcl', previous = 'dtpr', next = 'dtnx', suggested = 'dtsg' };
    struct Control {
        explicit Control(std::function<void(std::optional<std::string>)>&& callback) : complete(std::move(callback)) { }
        const std::function<void(std::optional<std::string>)> complete;
        std::atomic<bool> cancelled { false };
    };
    class Window final : public BWindow {
    public:
        Window(DateTimeValueHaiku model, BRect anchor, std::shared_ptr<Control> control)
            : BWindow(BRect(0, 0, 460, 420), "Choose date and time — Summit", B_TITLED_WINDOW,
                B_ASYNCHRONOUS_CONTROLS | B_AUTO_UPDATE_SIZE_LIMITS | B_NOT_ZOOMABLE | B_CLOSE_ON_ESCAPE)
            , m_model(std::move(model)), m_control(std::move(control))
        {
            m_value = new BTextControl("date-value", "Value:", m_model.current.c_str(), new BMessage(changed));
            m_value->SetModificationMessage(new BMessage(changed));
            m_value->TextView()->SetMaxBytes(64);
            m_value->SetExplicitMinSize(BSize(420, B_SIZE_UNSET));
            m_error = new BStringView("date-error", "");
            m_done = new BButton("date-done", "Done", new BMessage(accept));
            auto layout = BLayoutBuilder::Group<>(this, B_VERTICAL, 10).SetInsets(12);
            layout.Add(m_value).Add(new BStringView("date-format", m_model.format()));
            if (m_model.type != Type::Time) {
                m_calendar = new BPrivate::BCalendarView("date-calendar");
                m_calendar->SetSelectionMessage(new BMessage(selected));
                m_calendar->SetInvocationMessage(new BMessage(selected));
                m_calendar->SetWeekNumberHeaderVisible(m_model.type == Type::Week);
                m_calendar->SetStartOfWeek(B_WEEKDAY_MONDAY);
                m_month = new BStringView("date-month", "");
                layout.AddGroup(B_HORIZONTAL, 8)
                    .Add(new BButton("date-previous", "‹", new BMessage(previous)))
                    .Add(m_month, 1)
                    .Add(new BButton("date-next", "›", new BMessage(next))).End();
                layout.Add(m_calendar);
                // BDate uses the historical Julian/Gregorian transition.
                // Map the display into a Gregorian 400-year cycle so HTML's
                // proleptic Gregorian dates (including October 1582) work.
                auto today = BDate::CurrentDate(B_LOCAL_TIME);
                setCalendar(today.Year(), today.Month(), today.Day());
            }
            if (!m_model.suggestions.empty()) {
                auto* menu = new BPopUpMenu("Suggested values");
                for (auto& value : m_model.suggestions) {
                    if (m_model.parse(value)) {
                        auto* message = new BMessage(suggested);
                        message->AddString("value", value.c_str());
                        menu->AddItem(new BMenuItem(value.c_str(), message));
                    }
                }
                layout.Add(new BMenuField("date-suggestions", "Suggestions:", menu));
            }
            layout.Add(m_error).AddGroup(B_HORIZONTAL, 8)
                .Add(new BButton("date-clear", "Clear", new BMessage(clear)))
                .AddGlue().Add(new BButton("date-cancel", "Cancel", new BMessage(B_QUIT_REQUESTED))).Add(m_done).End();
            updateFromText();
            SetDefaultButton(m_done);
            m_value->MakeFocus();
            Layout(true);
            auto screen = BScreen().Frame();
            MoveTo(std::clamp(anchor.left, screen.left, std::max(screen.left, screen.right - Bounds().Width())),
                std::clamp(anchor.bottom + 8, screen.top + 24, std::max(screen.top + 24, screen.bottom - Bounds().Height())));
        }
        bool QuitRequested() override { finish(std::nullopt); return true; }
        void MessageReceived(BMessage* message) override
        {
            switch (message->what) {
            case changed: updateFromText(); return;
            case selected: updateFromCalendar(); return;
            case previous:
            case next: {
                if (!m_calendar) return;
                auto date = m_calendar->Date(); date.AddMonths(message->what == previous ? -1 : 1);
                m_calendar->SetDate(date); updateFromCalendar(); return;
            }
            case suggested:
                m_value->SetText(message->GetString("value", "")); updateFromText(); return;
            case clear:
                finish(std::string()); PostMessage(B_QUIT_REQUESTED); return;
            case accept: {
                std::string value = m_value->Text();
                if (!m_model.error(value).empty()) { updateFromText(); return; }
                if (auto parsed = m_model.parse(value)) value = DateTimeValueHaiku::text(*parsed);
                finish(std::move(value)); PostMessage(B_QUIT_REQUESTED); return;
            }
            default: BWindow::MessageReceived(message);
            }
        }
    private:
        void setCalendar(int year, int month, int day)
        {
            if (!m_calendar || year < 1 || year > 275760) return;
            const int displayYear = 2000 + year % 400;
            m_yearOffset = year - displayYear;
            m_calendar->SetDate(displayYear, month, day);
            BString caption = BDate::LongMonthName(month);
            caption << " " << year;
            m_month->SetText(caption);
        }
        void updateFromText()
        {
            const std::string value = m_value->Text();
            auto error = m_model.error(value);
            m_error->SetText(error.c_str());
            m_done->SetEnabled(error.empty());
            if (!m_calendar) return;
            auto date = m_model.parse(value);
            if (!date) return;
            if (m_model.type == Type::Week)
                date = WebCore::DateComponents::fromMillisecondsSinceEpochForDate(date->millisecondsSinceEpoch());
            if (date) setCalendar(date->fullYear(), date->month() + 1, m_model.type == Type::Month ? 1 : date->monthDay());
        }
        void updateFromCalendar()
        {
            if (!m_calendar) return;
            const int year = m_calendar->Year() + m_yearOffset;
            char buffer[64];
            std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d", year, int(m_calendar->Month()), int(m_calendar->Day()));
            std::string value(buffer);
            if (m_model.type == Type::Month)
                value.resize(value.size() - 3);
            else if (m_model.type == Type::Week) {
                if (auto day = WebCore::DateComponents::fromParsingDate(String::fromUTF8(value))) {
                    if (auto week = WebCore::DateComponents::fromMillisecondsSinceEpochForWeek(day->millisecondsSinceEpoch()))
                        value = DateTimeValueHaiku::text(*week);
                }
            } else if (m_model.type == Type::DateTimeLocal) {
                std::string time = "00:00";
                if (auto current = m_model.parse(m_value->Text())) {
                    if (auto parsedTime = WebCore::DateComponents::fromMillisecondsSinceMidnight(
                        current->hour() * 3600000.0 + current->minute() * 60000.0 + current->second() * 1000.0 + current->millisecond()))
                        time = DateTimeValueHaiku::text(*parsedTime);
                }
                value += "T" + time;
            }
            m_value->SetText(value.c_str());
            updateFromText();
        }
        void finish(std::optional<std::string> value)
        {
            if (std::exchange(m_finished, true) || m_control->cancelled) return;
            m_control->complete(std::move(value));
        }
        const DateTimeValueHaiku m_model;
        const std::shared_ptr<Control> m_control;
        BTextControl* m_value { nullptr };
        BStringView* m_error { nullptr };
        BStringView* m_month { nullptr };
        BPrivate::BCalendarView* m_calendar { nullptr };
        BButton* m_done { nullptr };
        int m_yearOffset { 0 };
        bool m_finished { false };
    };
public:
    NativeDateTimePickerHaiku(DateTimeValueHaiku model, BRect anchor, std::function<void(std::optional<std::string>)>&& completion)
        : m_control(std::make_shared<Control>(std::move(completion)))
    {
        auto* window = new Window(std::move(model), anchor, m_control);
        m_window = BMessenger(window); window->Show();
    }
    ~NativeDateTimePickerHaiku()
    {
        m_control->cancelled = true;
        BMessage message(B_QUIT_REQUESTED);
        m_window.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
    }
private:
    const std::shared_ptr<Control> m_control;
    BMessenger m_window;
};
}
