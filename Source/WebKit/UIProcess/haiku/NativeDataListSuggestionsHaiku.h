/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include <ListItem.h>
#include <ListView.h>
#include <MessageRunner.h>
#include <Messenger.h>
#include <Screen.h>
#include <ScrollView.h>
#include <String.h>
#include <Window.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace WebKit {

// The native looper owns the window and list. The engine owns only this
// cancellation handle; callbacks must dispatch back to the engine's run loop.
class NativeDataListSuggestionsHaiku final {
public:
    struct Item { std::string value; std::string label; };
    using Completion = std::function<void(std::optional<std::string>, uint64_t)>;
    enum class Key { Up, Down, Enter, Escape };

    NativeDataListSuggestionsHaiku(BMessenger view, Completion completion)
        : m_control(std::make_shared<Control>(view, std::move(completion))) { }
    ~NativeDataListSuggestionsHaiku() { cancel(); }
    static unsigned activeCount() { return s_active.load(); }
    BMessenger target() const { std::lock_guard lock(m_control->mutex); return m_control->target; }
    void cancel() { m_control->cancelled = true; target().SendMessage(updateMessage); }
    void update(std::vector<Item> items, BRect anchor, uint64_t generation)
    {
        {
            std::lock_guard lock(m_control->mutex);
            m_control->items = std::move(items);
            m_control->anchor = anchor;
            m_control->generation = generation;
        }
        target().SendMessage(updateMessage);
    }
    void key(Key key)
    {
        {
            std::lock_guard lock(m_control->mutex);
            m_control->keys.emplace_back(key, m_control->generation);
        }
        target().SendMessage(updateMessage);
    }
    status_t start()
    {
        if (std::exchange(m_started, true)) return B_NOT_ALLOWED;
        auto* data = new std::shared_ptr<Control>(m_control);
        ++s_active;
        auto thread = spawn_thread([](void* pointer) -> int32 {
            std::unique_ptr<std::shared_ptr<Control>> data(static_cast<std::shared_ptr<Control>*>(pointer));
            auto control = *data;
            status_t status = B_TIMED_OUT;
            const auto deadline = system_time() + 2000000;
            while (!control->cancelled && system_time() < deadline) {
                status = control->view.LockTargetWithTimeout(50000);
                if (status != B_TIMED_OUT && status != B_WOULD_BLOCK) break;
            }
            Window* window = nullptr;
            if (status == B_OK) {
                BLooper* looper = nullptr;
                auto* view = dynamic_cast<BView*>(control->view.Target(&looper));
                auto* owner = view ? view->Window() : nullptr;
                if (!control->cancelled && owner && owner->IsActive() && !owner->IsHidden() && !view->IsHidden()) {
                    window = new Window(control);
                    if (window->AddToSubset(owner) != B_OK) { delete window; window = nullptr; }
                }
                if (looper) looper->Unlock();
            }
            if (window) {
                {
                    std::lock_guard lock(control->mutex);
                    control->target = BMessenger(window);
                }
                // Begin hidden; the first update validates the owner's focus
                // again, after releasing its looper lock.
                if (window->Run() < B_OK) delete window;
                else control->target.SendMessage(updateMessage);
            } else finish(control, std::nullopt, 0);
            --s_active;
            return B_OK;
        }, "WebKit datalist", B_NORMAL_PRIORITY, data);
        if (thread < B_OK) { --s_active; delete data; return thread; }
        auto status = resume_thread(thread);
        if (status != B_OK) { kill_thread(thread); --s_active; delete data; }
        return status;
    }

private:
    static constexpr uint32 updateMessage = 'dlup', chooseMessage = 'dlch';
    struct Control {
        Control(BMessenger view, Completion completion) : view(view), completion(std::move(completion)) { }
        const BMessenger view;
        const Completion completion;
        std::mutex mutex;
        BMessenger target;
        std::vector<Item> items;
        BRect anchor;
        uint64_t generation { 0 };
        std::vector<std::pair<Key, uint64_t>> keys;
        std::atomic<bool> cancelled { false }, finished { false };
    };
    static void finish(const std::shared_ptr<Control>& control, std::optional<std::string> value, uint64_t generation)
    {
        if (!control->finished.exchange(true))
            control->completion(control->cancelled ? std::nullopt : std::move(value), generation);
    }
    class Row final : public BListItem {
    public:
        explicit Row(Item item) : m_item(std::move(item)) { }
        const std::string& value() const { return m_item.value; }
        void Update(BView* view, const BFont* font) override
        {
            BListItem::Update(view, font);
            font_height height; font->GetHeight(&height);
            SetHeight(std::ceil(height.ascent + height.descent + height.leading) + 12);
        }
        void DrawItem(BView* view, BRect rect, bool) override
        {
            const bool selected = IsSelected();
            view->SetHighColor(ui_color(selected ? B_LIST_SELECTED_BACKGROUND_COLOR : B_LIST_BACKGROUND_COLOR));
            view->FillRect(rect);
            view->SetLowColor(view->HighColor());
            BFont font; view->GetFont(&font);
            font_height height; font.GetHeight(&height);
            const float available = std::max(0.0f, rect.Width() - 16);
            BString value(m_item.value.c_str()), label(m_item.label.c_str());
            const bool hasLabel = !label.IsEmpty() && label != value;
            const float valueWidth = hasLabel ? std::min(font.StringWidth(value.String()), available * .55f) : available;
            font.TruncateString(&value, B_TRUNCATE_END, valueWidth);
            view->SetHighColor(ui_color(selected ? B_LIST_SELECTED_ITEM_TEXT_COLOR : B_LIST_ITEM_TEXT_COLOR));
            const auto baseline = rect.top + (rect.Height() - height.ascent - height.descent) / 2 + height.ascent;
            view->DrawString(value.String(), BPoint(rect.left + 8, baseline));
            if (hasLabel) {
                font.TruncateString(&label, B_TRUNCATE_END, std::max(0.0f, available - valueWidth - 12));
                if (!selected) view->SetHighColor(tint_color(view->HighColor(), B_LIGHTEN_1_TINT));
                view->DrawString(label.String(), BPoint(rect.left + 20 + valueWidth, baseline));
            }
        }
    private:
        Item m_item;
    };
    class List final : public BListView {
    public:
        explicit List(BRect frame) : BListView(frame, "datalist", B_SINGLE_SELECTION_LIST, B_FOLLOW_ALL, B_WILL_DRAW | B_FRAME_EVENTS) { }
        ~List() override { clear(); }
        void clear() { while (auto* item = RemoveItem(int32(0))) delete item; }
        void MouseDown(BPoint point) override
        {
            const auto index = IndexOf(point);
            if (index >= 0) { Select(index); Invoke(); }
        }
    };
    class Activity {
    protected:
        Activity() { ++s_active; }
        ~Activity() { --s_active; }
    };
    class CompletionAfterDestruction {
    protected:
        explicit CompletionAfterDestruction(std::shared_ptr<Control> control) : m_control(std::move(control)) { }
        ~CompletionAfterDestruction() { finish(m_control, std::move(m_value), m_generation); }
        std::optional<std::string> m_value;
        uint64_t m_generation { 0 };
    private:
        std::shared_ptr<Control> m_control;
    };
    class Window final : private Activity, private CompletionAfterDestruction, public BWindow {
    public:
        explicit Window(std::shared_ptr<Control> control)
            : CompletionAfterDestruction(control)
            , BWindow(BRect(0, 0, 300, 100), "WebKit suggestions", B_NO_BORDER_WINDOW_LOOK, B_FLOATING_SUBSET_WINDOW_FEEL,
                B_AVOID_FOCUS | B_NOT_MOVABLE | B_NOT_CLOSABLE | B_NOT_ZOOMABLE | B_NOT_MINIMIZABLE | B_NOT_RESIZABLE
                    | B_WILL_ACCEPT_FIRST_CLICK | B_ASYNCHRONOUS_CONTROLS)
            , m_control(std::move(control))
        {
            m_list = new List(BRect(0, 0, Bounds().Width() - B_V_SCROLL_BAR_WIDTH, Bounds().Height()));
            AddChild(new BScrollView("datalist-scroll", m_list, B_FOLLOW_ALL, 0, false, true, B_NO_BORDER));
            m_list->SetInvocationMessage(new BMessage(chooseMessage));
            m_list->SetTarget(this);
            BMessage update(updateMessage);
            m_timer = std::make_unique<BMessageRunner>(BMessenger(this), &update, 100000);
        }
        void MessageReceived(BMessage* message) override
        {
            if (message->what == updateMessage) {
                refresh();
                std::vector<std::pair<Key, uint64_t>> keys;
                {
                    std::lock_guard lock(m_control->mutex);
                    // Keep keys queued until the native list has caught up.
                    if (m_generation == m_control->generation) keys.swap(m_control->keys);
                }
                for (auto [key, generation] : keys)
                    if (!m_closing && generation == m_generation) handleKey(key);
                return;
            }
            if (message->what == chooseMessage) { choose(); return; }
            BWindow::MessageReceived(message);
        }
    private:
        void dismiss() { m_closing = true; PostMessage(B_QUIT_REQUESTED); }
        void handleKey(Key key)
        {
            if (key == Key::Escape) { dismiss(); return; }
            if (key == Key::Enter) { choose(); return; }
            const int32 count = m_list->CountItems();
            auto index = m_list->CurrentSelection();
            if (count && (key == Key::Up || key == Key::Down)) {
                index = key == Key::Down ? (index + 1) % count : (index <= 0 ? count - 1 : index - 1);
                m_list->Select(index);
                m_list->ScrollToSelection();
            }
        }
        void choose()
        {
            if (m_closing) return;
            if (auto* item = static_cast<Row*>(m_list->ItemAt(m_list->CurrentSelection()))) m_value = item->value();
            dismiss();
        }
        void refresh()
        {
            if (m_closing) return;
            if (m_control->cancelled || !m_control->view.IsValid()) { dismiss(); return; }
            // Never wait for an owner that might be waiting on app_server.
            if (m_control->view.LockTargetWithTimeout(0) != B_OK) return;
            BLooper* looper = nullptr;
            auto* view = dynamic_cast<BView*>(m_control->view.Target(&looper));
            auto* owner = view ? view->Window() : nullptr;
            const bool available = owner && owner->IsActive() && !owner->IsHidden() && !owner->IsMinimized() && !view->IsHidden();
            if (looper) looper->Unlock();
            if (!available) { dismiss(); return; }
            BRect anchor;
            std::vector<Item> items;
            {
                std::lock_guard lock(m_control->mutex);
                if (m_generation == m_control->generation) return;
                m_generation = m_control->generation;
                anchor = m_control->anchor;
                items = m_control->items;
            }
            if (items.empty() || !anchor.IsValid() || !std::isfinite(anchor.left) || !std::isfinite(anchor.top)
                || !std::isfinite(anchor.right) || !std::isfinite(anchor.bottom)) { dismiss(); return; }
            m_list->clear();
            for (auto& item : items) m_list->AddItem(new Row(std::move(item)));
            m_list->ScrollTo(0, 0);
            const auto screen = BScreen(this).Frame();
            const float width = std::min(std::max(anchor.Width(), 300.0f), screen.Width());
            const float height = std::min(m_list->ItemAt(0)->Height() * std::min<size_t>(8, items.size()), screen.Height());
            const float x = std::clamp(anchor.left, screen.left, screen.right - width);
            float y = anchor.bottom + 1;
            if (y + height > screen.bottom) y = anchor.top - height - 1;
            y = std::clamp(y, screen.top, screen.bottom - height);
            ResizeTo(width, height);
            MoveTo(x, y);
            if (IsHidden()) Show();
        }
        const std::shared_ptr<Control> m_control;
        List* m_list { nullptr };
        std::unique_ptr<BMessageRunner> m_timer;
        bool m_closing { false };
    };
    const std::shared_ptr<Control> m_control;
    bool m_started { false };
    inline static std::atomic<unsigned> s_active { 0 };
};
}
