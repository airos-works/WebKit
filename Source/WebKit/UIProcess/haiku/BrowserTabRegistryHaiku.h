/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#include "WebPageProxyIdentifier.h"
#include "SummitHaikuTypes.h"
#include <functional>
#include <wtf/HashMap.h>
#include <wtf/Vector.h>
#include <wtf/text/WTFString.h>

namespace WebKit {

// A tab group of a browser window (BrowserTabRegistryHaiku::setWindowGroups).
struct BrowserTabGroupHaiku {
    int32_t identifier { -1 };
    uint64_t windowIdentifier { 0 };
    String title;
    // Chrome's: grey, blue, red, yellow, green, pink, purple, cyan, orange.
    String color;
    bool collapsed { false };
    // Its tabs, adjacent, in the window's order.
    Vector<WebPageProxyIdentifier> pages;
    // Where its first tab is and how many tabs the window has (a group
    // that moves along its window changes the first, not the second).
    size_t index { 0 };
    size_t windowTabCount { 0 };
};

// Main-thread metadata only. The native SDK validates page ownership before
// updating this profile's registry; WebKit retains ownership of the pages.
class BrowserTabRegistryHaiku {
public:
    struct Window {
        uint64_t identifier;
        BMessenger messenger;
        Vector<WebPageProxyIdentifier> pages;
        std::optional<WebPageProxyIdentifier> activePage;
    };
    struct Tab {
        uint64_t windowIdentifier;
        size_t index;
        bool active;
    };

    struct Snapshot {
        Vector<Window> windows;
        std::optional<uint64_t> focusedWindow;
    };
    using Observer = std::function<void(const Snapshot& before, const Snapshot& after)>;
    // Observers see committed, independent snapshots and may unregister while
    // running. Setting an observer does not synthesize creation events.
    void setObserver(Observer observer) { m_observer = WTF::move(observer); }

    // An empty page list removes the window. Moving a page removes it from its
    // previous window. Focused windows move to the front of the window order.
    std::expected<uint64_t, status_t> update(const BMessenger&, const Vector<WebPageProxyIdentifier>&,
        std::optional<WebPageProxyIdentifier> activePage, bool focused);
    void removePage(WebPageProxyIdentifier);
    void clear();

    // The browser's pinned tabs. A page leaves the set when it closes.
    // The pinned observer hears of each change.
    using PinnedObserver = std::function<void(WebPageProxyIdentifier)>;
    void setPinnedObserver(PinnedObserver observer) { m_pinnedObserver = WTF::move(observer); }
    void setPinned(WebPageProxyIdentifier, bool pinned);
    bool isPinned(WebPageProxyIdentifier identifier) const { return m_pinnedPages.contains(identifier); }
    // The browser's unloaded tabs (Tab.discarded), which load when selected,
    // with the address and title they show until then.
    struct DiscardedTab {
        String url, title;
    };
    void setDiscarded(WebPageProxyIdentifier identifier, std::optional<DiscardedTab> discarded)
    {
        bool changed = discarded.has_value() != isDiscarded(identifier);
        if (discarded)
            m_discardedPages.set(identifier, WTF::move(*discarded));
        else
            m_discardedPages.remove(identifier);
        if (changed)
            tabDidChange(identifier, TabChangeDiscarded);
    }
    bool isDiscarded(WebPageProxyIdentifier identifier) const { return m_discardedPages.contains(identifier); }
    // Whether the browser can show a tab's page in Reader view, and does.
    struct ReaderState {
        bool available = false, active = false;
    };
    // Whether the state changed.
    bool setReader(WebPageProxyIdentifier identifier, ReaderState state)
    {
        auto old = reader(identifier);
        if (old.available == state.available && old.active == state.active)
            return false;
        if (!state.available && !state.active)
            m_readerPages.remove(identifier);
        else
            m_readerPages.set(identifier, state);
        return true;
    }
    ReaderState reader(WebPageProxyIdentifier identifier) const { return m_readerPages.getOptional(identifier).value_or(ReaderState { }); }
    const DiscardedTab* discardedTab(WebPageProxyIdentifier identifier) const
    {
        auto entry = m_discardedPages.find(identifier);
        return entry == m_discardedPages.end() ? nullptr : &entry->value;
    }
    // Window frames (screen coordinates) as the browser reports them. The
    // frame observer hears of each registered window whose frame changed.
    using FrameObserver = std::function<void(uint64_t windowIdentifier)>;
    void setFrameObserver(FrameObserver observer) { m_frameObserver = WTF::move(observer); }
    void setFrame(const BMessenger& window, BRect frame);
    std::optional<BRect> frame(const BMessenger& window) const;
    // The button (screen coordinates) an extension's action popup in a window
    // opens under; an invalid rect forgets it.
    void setActionAnchor(const BMessenger& window, const String& extension, BRect button);
    std::optional<BRect> actionAnchor(const BMessenger& window, const String& extension) const;

    // The browser's tab groups (extensions' tabGroups): the host owns them
    // and submits each window's with BWebKitContext::SetBrowserWindowTabGroups.
    using TabGroup = BrowserTabGroupHaiku;
    // Replaces a registered window's groups (B_BAD_VALUE for an unknown
    // window, an identifier below 1 or used twice). Tabs not in the window
    // are left out; a group without tabs is gone. An identifier that another
    // window had moves here.
    status_t setWindowGroups(const BMessenger& window, Vector<TabGroup>&&);
    // The groups as last published, windows in the registry's order.
    const Vector<TabGroup>& groups() const { return m_publishedGroups; }
    const TabGroup* group(int32_t identifier) const;
    // The group of a tab, -1 for none.
    int32_t groupOf(WebPageProxyIdentifier) const;
    // Hears of every change to the published groups (also when a window or
    // tab of a group closes), after the tab observer heard of that change.
    using GroupObserver = std::function<void(const Vector<TabGroup>& before, const Vector<TabGroup>& after)>;
    void setGroupObserver(GroupObserver observer) { m_groupObserver = WTF::move(observer); }

    // What extensions see of a tab beyond its place in a window: reported by
    // the browser (BWebKitContext::SetBrowserTabProperties), set by
    // extensions (tabs.update, tabs.hide...) or learned from the page.
    struct TabExtras {
        // Firefox's Tab.hidden and attention, Chrome's splitViewId (-1: none).
        bool hidden = false;
        bool attention = false;
        int32_t splitView = -1;
        // Tab.autoDiscardable, and Firefox's successorTabId.
        bool autoDiscardable = true;
        std::optional<WebPageProxyIdentifier> successor;
        // The favicon WebCore loaded and the address of the page it is for.
        String iconURL, iconPageURL;
        // When the tab was last active in its window (Tab.lastAccessed),
        // milliseconds since the epoch.
        double lastAccessed = 0;
        // What extensions were last told of its sound and capture.
        bool reportedAudible = false, reportedMuted = false;
        uint8_t reportedSharing = 0;
        // The last change of its muting (MutedInfo): "user" or "extension",
        // and the extension's unique identifier.
        String mutedReason, mutedExtension;
        // tabs.setZoomSettings: "automatic", "manual" or "disabled";
        // "per-origin" or "per-tab".
        String zoomMode, zoomScope;
        // sessions.setTabValue: extension (unique identifier), key, JSON.
        HashMap<String, HashMap<String, String>> sessionValues;
    };
    TabExtras& extras(WebPageProxyIdentifier identifier) { return m_tabExtras.ensure(identifier, [] { return TabExtras { }; }).iterator->value; }
    const TabExtras* extrasIfExists(WebPageProxyIdentifier identifier) const
    {
        auto entry = m_tabExtras.find(identifier);
        return entry == m_tabExtras.end() ? nullptr : &entry->value;
    }
    // What changed in a tab's extras (or discarded state, sound, capture).
    enum TabChange : uint32_t {
        TabChangeIcon = 1 << 0,
        TabChangeDiscarded = 1 << 1,
        TabChangeAutoDiscardable = 1 << 2,
        TabChangeHidden = 1 << 3,
        TabChangeAttention = 1 << 4,
        TabChangeSharing = 1 << 5,
        TabChangeSplitView = 1 << 6,
        TabChangeAudible = 1 << 7,
        TabChangeMuted = 1 << 8,
    };
    using TabObserver = std::function<void(WebPageProxyIdentifier, uint32_t changes)>;
    void setTabObserver(TabObserver observer) { m_tabObserver = WTF::move(observer); }
    void tabDidChange(WebPageProxyIdentifier identifier, uint32_t changes)
    {
        if (changes && m_tabObserver)
            m_tabObserver(identifier, changes);
    }
    // A window's: its type and state as the browser reports them
    // (BWebKitContext::SetBrowserWindowProperties), Firefox's titlePreface
    // and sessions.setWindowValue's values.
    struct WindowExtras {
        String type { "normal"_s };
        String state { "normal"_s };
        String titlePreface;
        HashMap<String, HashMap<String, String>> sessionValues;
    };
    WindowExtras& windowExtras(const BMessenger&);
    const WindowExtras* windowExtrasIfExists(const BMessenger&) const;
    // A view that takes another's place as the same tab (DISCARD_TAB, a
    // change between a web page and an extension page): tabs.onReplaced.
    void setReplacement(WebPageProxyIdentifier old, WebPageProxyIdentifier replacement);
    std::optional<WebPageProxyIdentifier> replacementOf(WebPageProxyIdentifier old) const;
    std::optional<WebPageProxyIdentifier> replacedBy(WebPageProxyIdentifier replacement) const;

    Vector<Window> windows() const;
    std::optional<Window> window(uint64_t) const;
    std::optional<Tab> tab(WebPageProxyIdentifier) const;
    std::optional<uint64_t> focusedWindow() const;

private:
    void publish(Vector<Window>&&, std::optional<uint64_t> focusedWindow);
    // The submitted groups that still have tabs in their windows.
    void publishGroups();
    Observer m_observer;
    GroupObserver m_groupObserver;
    // As the host submitted them, by window.
    Vector<TabGroup> m_groups;
    Vector<TabGroup> m_publishedGroups;
    PinnedObserver m_pinnedObserver;
    Vector<WebPageProxyIdentifier> m_pinnedPages;
    HashMap<WebPageProxyIdentifier, DiscardedTab> m_discardedPages;
    HashMap<WebPageProxyIdentifier, ReaderState> m_readerPages;
    Vector<std::pair<BMessenger, BRect>> m_frames;
    HashMap<WebPageProxyIdentifier, TabExtras> m_tabExtras;
    TabObserver m_tabObserver;
    Vector<std::pair<BMessenger, WindowExtras>> m_windowExtras;
    Vector<std::pair<WebPageProxyIdentifier, WebPageProxyIdentifier>> m_replacements;
    struct ActionAnchor {
        BMessenger window;
        String extension;
        BRect button;
    };
    Vector<ActionAnchor> m_actionAnchors;
    FrameObserver m_frameObserver;
    Vector<Window> m_windows;
    std::optional<uint64_t> m_focusedWindow;
    uint64_t m_nextWindowIdentifier { 1 };
};

} // namespace WebKit
