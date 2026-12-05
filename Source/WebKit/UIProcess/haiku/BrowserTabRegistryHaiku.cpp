/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "BrowserTabRegistryHaiku.h"

#include <wtf/HashSet.h>
#include <wtf/MainThread.h>
#include <wtf/WallTime.h>

namespace WebKit {

void BrowserTabRegistryHaiku::publish(Vector<Window>&& windows, std::optional<uint64_t> focusedWindow)
{
    bool changed = focusedWindow != m_focusedWindow || windows.size() != m_windows.size();
    for (size_t i = 0; !changed && i < windows.size(); ++i) {
        auto& oldWindow = m_windows[i];
        auto& newWindow = windows[i];
        changed = oldWindow.identifier != newWindow.identifier || oldWindow.messenger != newWindow.messenger
            || oldWindow.pages != newWindow.pages || oldWindow.activePage != newWindow.activePage;
    }
    if (!changed)
        return;
    // Tab.lastAccessed: a tab that became the active one of its window, or
    // of the window that took the focus; a new tab when it opened.
    double now = WallTime::now().secondsSinceEpoch().milliseconds();
    for (auto& window : windows) {
        auto old = m_windows.findIf([&](auto& candidate) { return candidate.identifier == window.identifier; });
        bool focusedNow = focusedWindow == window.identifier && m_focusedWindow != window.identifier;
        if (window.activePage && (old == notFound || m_windows[old].activePage != window.activePage || focusedNow))
            extras(*window.activePage).lastAccessed = now;
        for (auto page : window.pages) {
            if (auto& tab = extras(page); !tab.lastAccessed)
                tab.lastAccessed = now;
        }
    }
    Snapshot before { WTF::move(m_windows), m_focusedWindow };
    m_windows = WTF::move(windows);
    m_focusedWindow = focusedWindow;
    // Copy both the callback and new state so a nested update or unregister
    // cannot invalidate the arguments of the current callback.
    if (auto observer = m_observer) {
        Snapshot after { m_windows, m_focusedWindow };
        observer(before, after);
    }
    // A closed window or tab can end a group, or move one along its window.
    publishGroups();
}

static bool sameGroup(const BrowserTabGroupHaiku& a, const BrowserTabGroupHaiku& b)
{
    return a.identifier == b.identifier && a.windowIdentifier == b.windowIdentifier && a.title == b.title && a.color == b.color
        && a.collapsed == b.collapsed && a.pages == b.pages && a.index == b.index && a.windowTabCount == b.windowTabCount;
}

void BrowserTabRegistryHaiku::publishGroups()
{
    Vector<TabGroup> groups;
    for (auto& window : m_windows) {
        for (auto& submitted : m_groups) {
            if (submitted.windowIdentifier != window.identifier)
                continue;
            TabGroup group = submitted;
            group.pages.removeAllMatching([&](auto page) { return !window.pages.contains(page); });
            if (group.pages.isEmpty())
                continue;
            group.index = window.pages.find(group.pages.first());
            group.windowTabCount = window.pages.size();
            groups.append(WTF::move(group));
        }
    }
    bool changed = groups.size() != m_publishedGroups.size();
    for (size_t i = 0; !changed && i < groups.size(); ++i)
        changed = !sameGroup(groups[i], m_publishedGroups[i]);
    if (!changed)
        return;
    auto before = std::exchange(m_publishedGroups, WTF::move(groups));
    if (auto observer = m_groupObserver) {
        auto after = m_publishedGroups;
        observer(before, after);
    }
}

status_t BrowserTabRegistryHaiku::setWindowGroups(const BMessenger& messenger, Vector<TabGroup>&& groups)
{
    ASSERT(isMainThread());
    auto window = m_windows.findIf([&](auto& candidate) { return candidate.messenger == messenger; });
    if (window == notFound)
        return groups.isEmpty() ? B_OK : B_BAD_VALUE;
    auto identifier = m_windows[window].identifier;
    HashSet<int32_t> identifiers;
    for (auto& group : groups) {
        if (group.identifier < 1 || !identifiers.add(group.identifier).isNewEntry)
            return B_BAD_VALUE;
        group.windowIdentifier = identifier;
    }
    m_groups.removeAllMatching([&](auto& group) { return group.windowIdentifier == identifier || identifiers.contains(group.identifier); });
    // Windows that closed take their groups with them.
    m_groups.removeAllMatching([&](auto& group) {
        return !m_windows.containsIf([&](auto& candidate) { return candidate.identifier == group.windowIdentifier; });
    });
    m_groups.appendVector(WTF::move(groups));
    publishGroups();
    return B_OK;
}

const BrowserTabRegistryHaiku::TabGroup* BrowserTabRegistryHaiku::group(int32_t identifier) const
{
    ASSERT(isMainThread());
    for (auto& group : m_publishedGroups) {
        if (group.identifier == identifier)
            return &group;
    }
    return nullptr;
}

int32_t BrowserTabRegistryHaiku::groupOf(WebPageProxyIdentifier page) const
{
    ASSERT(isMainThread());
    for (auto& group : m_publishedGroups) {
        if (group.pages.contains(page))
            return group.identifier;
    }
    return -1;
}

std::expected<uint64_t, status_t> BrowserTabRegistryHaiku::update(const BMessenger& messenger, const Vector<WebPageProxyIdentifier>& pages,
    std::optional<WebPageProxyIdentifier> activePage, bool focused)
{
    ASSERT(isMainThread());
    HashSet<WebPageProxyIdentifier> incomingPages;
    for (auto page : pages) {
        if (!incomingPages.add(page).isNewEntry)
            return makeUnexpected(B_BAD_VALUE);
    }
    if (activePage && !incomingPages.contains(*activePage))
        return makeUnexpected(B_BAD_VALUE);
    auto existing = m_windows.findIf([&](auto& window) { return window.messenger == messenger; });
    if (pages.isEmpty()) {
        if (existing == notFound)
            return uint64_t { 0 };
        auto identifier = m_windows[existing].identifier;
        auto windows = m_windows;
        windows.removeAt(existing);
        publish(WTF::move(windows), m_focusedWindow == identifier ? std::nullopt : m_focusedWindow);
        return identifier;
    }
    if (!messenger.IsValid())
        return makeUnexpected(B_BAD_VALUE);
    if (existing == notFound && m_nextWindowIdentifier == std::numeric_limits<uint64_t>::max())
        return makeUnexpected(B_ERROR);

    auto identifier = existing != notFound ? m_windows[existing].identifier : m_nextWindowIdentifier++;
    // Validate first, then publish a complete replacement. A move may affect
    // several windows, but observers only see the final ownership and order.
    auto windows = m_windows;
    for (auto& window : windows) {
        if (window.identifier == identifier)
            continue;
        window.pages.removeAllMatching([&](auto page) { return incomingPages.contains(page); });
        if (window.activePage && !window.pages.contains(*window.activePage))
            window.activePage = std::nullopt;
    }
    windows.removeAllMatching([](auto& window) { return window.pages.isEmpty(); });
    auto index = windows.findIf([&](auto& window) { return window.identifier == identifier; });
    Window replacement { identifier, messenger, pages, activePage };
    if (index == notFound) {
        windows.append(WTF::move(replacement));
        index = windows.size() - 1;
    } else
        windows[index] = WTF::move(replacement);
    auto focusedWindow = m_focusedWindow;
    if (focused) {
        focusedWindow = identifier;
        if (index) {
            auto window = WTF::move(windows[index]);
            windows.removeAt(index);
            windows.insert(0, WTF::move(window));
        }
    } else if (focusedWindow == identifier)
        focusedWindow = std::nullopt;
    if (focusedWindow && !windows.containsIf([&](auto& window) { return window.identifier == *focusedWindow; }))
        focusedWindow = std::nullopt;
    publish(WTF::move(windows), focusedWindow);
    return identifier;
}

void BrowserTabRegistryHaiku::setFrame(const BMessenger& window, BRect frame)
{
    ASSERT(isMainThread());
    if (auto previous = this->frame(window); previous && *previous == frame)
        return;
    // Forget closed windows' frames.
    m_frames.removeAllMatching([&](auto& entry) { return entry.first == window || !entry.first.IsValid(); });
    m_frames.append({ window, frame });
    if (!m_frameObserver)
        return;
    for (auto& registered : m_windows) {
        if (registered.messenger == window) {
            m_frameObserver(registered.identifier);
            break;
        }
    }
}

void BrowserTabRegistryHaiku::setActionAnchor(const BMessenger& window, const String& extension, BRect button)
{
    ASSERT(isMainThread());
    // Forget closed windows' anchors.
    m_actionAnchors.removeAllMatching([&](auto& entry) {
        return (entry.window == window && entry.extension == extension) || !entry.window.IsValid();
    });
    if (button.IsValid())
        m_actionAnchors.append({ window, extension, button });
}

std::optional<BRect> BrowserTabRegistryHaiku::actionAnchor(const BMessenger& window, const String& extension) const
{
    ASSERT(isMainThread());
    for (auto& anchor : m_actionAnchors) {
        if (anchor.window == window && anchor.extension == extension)
            return anchor.button;
    }
    return std::nullopt;
}

std::optional<BRect> BrowserTabRegistryHaiku::frame(const BMessenger& window) const
{
    ASSERT(isMainThread());
    for (auto& entry : m_frames) {
        if (entry.first == window)
            return entry.second;
    }
    return std::nullopt;
}

void BrowserTabRegistryHaiku::setPinned(WebPageProxyIdentifier identifier, bool pinned)
{
    ASSERT(isMainThread());
    if (pinned == isPinned(identifier))
        return;
    if (pinned)
        m_pinnedPages.append(identifier);
    else
        m_pinnedPages.removeFirst(identifier);
    if (m_pinnedObserver)
        m_pinnedObserver(identifier);
}

auto BrowserTabRegistryHaiku::windowExtras(const BMessenger& window) -> WindowExtras&
{
    ASSERT(isMainThread());
    for (auto& entry : m_windowExtras) {
        if (entry.first == window)
            return entry.second;
    }
    // Forget closed windows'.
    m_windowExtras.removeAllMatching([](auto& entry) { return !entry.first.IsValid(); });
    m_windowExtras.append({ window, WindowExtras { } });
    return m_windowExtras.last().second;
}

auto BrowserTabRegistryHaiku::windowExtrasIfExists(const BMessenger& window) const -> const WindowExtras*
{
    ASSERT(isMainThread());
    for (auto& entry : m_windowExtras) {
        if (entry.first == window)
            return &entry.second;
    }
    return nullptr;
}

void BrowserTabRegistryHaiku::setReplacement(WebPageProxyIdentifier old, WebPageProxyIdentifier replacement)
{
    ASSERT(isMainThread());
    m_replacements.removeAllMatching([&](auto& entry) { return entry.first == old || entry.second == replacement; });
    // A replacement is announced just before the window reports its tabs:
    // the last few are enough.
    if (m_replacements.size() >= 32)
        m_replacements.removeAt(0);
    m_replacements.append({ old, replacement });
    // The tab keeps what the browser and extensions said of it.
    if (auto* extras = extrasIfExists(old)) {
        auto copy = *extras;
        this->extras(replacement) = WTF::move(copy);
    }
}

std::optional<WebPageProxyIdentifier> BrowserTabRegistryHaiku::replacementOf(WebPageProxyIdentifier old) const
{
    for (auto& entry : m_replacements) {
        if (entry.first == old)
            return entry.second;
    }
    return std::nullopt;
}

std::optional<WebPageProxyIdentifier> BrowserTabRegistryHaiku::replacedBy(WebPageProxyIdentifier replacement) const
{
    for (auto& entry : m_replacements) {
        if (entry.second == replacement)
            return entry.first;
    }
    return std::nullopt;
}

void BrowserTabRegistryHaiku::removePage(WebPageProxyIdentifier identifier)
{
    ASSERT(isMainThread());
    m_tabExtras.remove(identifier);
    // A view closed after SetBrowserTabReplaced named its replacement (an
    // unloaded copy) takes the replacement's place at once, so that
    // extensions hear tabs.onReplaced rather than onRemoved and onCreated.
    auto replacement = replacementOf(identifier);
    if (replacement && m_windows.containsIf([&](auto& window) { return window.pages.contains(*replacement); }))
        replacement = std::nullopt;
    for (auto& extras : m_tabExtras.values()) {
        if (extras.successor == identifier)
            extras.successor = replacement;
    }
    if (m_pinnedPages.removeFirst(identifier) && replacement && !m_pinnedPages.contains(*replacement))
        m_pinnedPages.append(*replacement);
    m_discardedPages.remove(identifier);
    m_readerPages.remove(identifier);
    auto windows = m_windows;
    for (auto& window : windows) {
        auto index = window.pages.find(identifier);
        if (index == notFound)
            continue;
        if (replacement)
            window.pages[index] = *replacement;
        else
            window.pages.removeAt(index);
        if (window.activePage == identifier)
            window.activePage = replacement;
    }
    windows.removeAllMatching([](auto& window) { return window.pages.isEmpty(); });
    auto focusedWindow = m_focusedWindow;
    if (focusedWindow && !windows.containsIf([&](auto& window) { return window.identifier == *focusedWindow; }))
        focusedWindow = std::nullopt;
    publish(WTF::move(windows), focusedWindow);
}

void BrowserTabRegistryHaiku::clear()
{
    ASSERT(isMainThread());
    publish({ }, std::nullopt);
    // Do not recycle IDs: a retained extension window must stay invalid.
}

Vector<BrowserTabRegistryHaiku::Window> BrowserTabRegistryHaiku::windows() const
{
    ASSERT(isMainThread());
    return m_windows;
}

std::optional<BrowserTabRegistryHaiku::Window> BrowserTabRegistryHaiku::window(uint64_t identifier) const
{
    ASSERT(isMainThread());
    auto index = m_windows.findIf([&](auto& window) { return window.identifier == identifier; });
    if (index == notFound)
        return std::nullopt;
    return m_windows[index];
}

std::optional<BrowserTabRegistryHaiku::Tab> BrowserTabRegistryHaiku::tab(WebPageProxyIdentifier identifier) const
{
    ASSERT(isMainThread());
    for (auto& window : m_windows) {
        auto index = window.pages.find(identifier);
        if (index != notFound)
            return Tab { window.identifier, index, window.activePage == identifier };
    }
    return std::nullopt;
}

std::optional<uint64_t> BrowserTabRegistryHaiku::focusedWindow() const
{
    ASSERT(isMainThread());
    return m_focusedWindow;
}

} // namespace WebKit
