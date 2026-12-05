/*
 * Copyright (C) 2026 air/OS contributors.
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
 * IMPLIED WARRANTIES ARE DISCLAIMED. IN NO EVENT SHALL THE AUTHORS BE LIABLE
 * FOR ANY DAMAGES ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE.
 */

// What air/OS's screen reader sees of a page (summit#226). The browser's
// view publishes the page as a BAccessible tree (AccessibilityMirrorHaiku in
// the UI process), but WebCore's accessibility tree lives here: the view asks
// for it (accessibilityTreeHaiku, which turns accessibility on while a
// screen reader listens) as JSON. Changes to single nodes (a value, the
// caret, a check box, the focus) follow 30 ms later with just those nodes;
// for anything else this process says that the tree changed and the view
// asks for all of it again, at most every 150 ms, or less often where the
// tree is expensive, so that a busy page spends at most a tenth of its time
// on it. What the page's live regions say travels with the changes.
// Nothing here runs unless a screen reader asked.

#include "config.h"
#include "WebPage.h"

#include "MessageSenderInlines.h"
#include "WebFrame.h"
#include "WebPageProxyMessages.h"
#include <WebCore/AXCoreObject.h>
#include <WebCore/AXObjectCache.h>
#include <WebCore/AXUtilities.h>
#include <WebCore/AccessibilityObject.h>
#include <WebCore/Document.h>
#include <WebCore/LocalFrame.h>
#include <WebCore/LocalFrameInlines.h>
#include <WebCore/LocalFrameView.h>
#include <WebCore/Page.h>
#include <wtf/Deque.h>
#include <cstdio>
#include <cstdlib>
#include <wtf/JSONValues.h>
#include <wtf/RunLoop.h>

namespace WebKit {
using namespace WebCore;

// air/OS's B_ACCESSIBLE_STATE_* and B_ACCESSIBLE_ACTION_* bits
// (<private/interface/Accessible.h>), which this process can not include.
namespace AccessibleHaiku {
enum : uint64_t {
    StateFocusable = 1ULL << 0, StateFocused = 1ULL << 1, StateDisabled = 1ULL << 2, StateCheckable = 1ULL << 3, StateChecked = 1ULL << 4,
    StateMixed = 1ULL << 5, StatePressed = 1ULL << 6, StateSelectable = 1ULL << 7, StateSelected = 1ULL << 8, StateMultiSelectable = 1ULL << 9,
    StateExpandable = 1ULL << 10, StateExpanded = 1ULL << 11, StateEditable = 1ULL << 12, StateReadOnly = 1ULL << 13, StateProtected = 1ULL << 15,
    StateOffscreen = 1ULL << 17, StateRequired = 1ULL << 21, StateInvalid = 1ULL << 22, StateHasPopup = 1ULL << 24, StateVisited = 1ULL << 25,
};
enum : uint32_t {
    ActionPress = 1 << 0, ActionFocus = 1 << 1, ActionIncrement = 1 << 2, ActionDecrement = 1 << 3, ActionSelect = 1 << 4, ActionExpand = 1 << 5,
    ActionCollapse = 1 << 6, ActionScrollTo = 1 << 8,
};
}

// SUMMIT_AX_TRACE=1: what each tree costs.
static bool accessibilityTraceHaiku()
{
    static bool trace = getenv("SUMMIT_AX_TRACE");
    return trace;
}

// Pages larger than this are cut off breadth first: a screen reader gets
// the page's structure and the start of long lists.
static constexpr unsigned maximumAccessibilityNodesHaiku = 6000;

static AXObjectCache* accessibilityCacheHaiku(WebPage& page)
{
    RefPtr frame = page.mainWebFrame().coreLocalFrame();
    RefPtr document = frame ? frame->document() : nullptr;
    return document ? document->axObjectCache() : nullptr;
}

// The first help or summary text, which the ATK and AT-SPI ports give as
// the description.
static String accessibleDescriptionHaiku(AXCoreObject& object)
{
    Vector<AccessibilityText> texts;
    object.accessibilityText(texts);
    for (auto& text : texts) {
        if (!text.text.isEmpty() && (text.textSource == AccessibilityTextSource::Help || text.textSource == AccessibilityTextSource::Summary))
            return text.text;
    }
    return { };
}

// The accessible name: the first text the accessible name computation gives
// that is not help or a summary (as the ATK and AT-SPI ports take it).
static String accessibleNameHaiku(AXCoreObject& object)
{
    if (object.role() == AccessibilityRole::ListBoxOption || object.role() == AccessibilityRole::MenuListOption) {
        auto value = object.stringValue();
        if (!value.isEmpty())
            return value;
    }
    Vector<AccessibilityText> texts;
    object.accessibilityText(texts);
    for (auto& text : texts) {
        if (!text.text.isEmpty() && text.textSource != AccessibilityTextSource::Help && text.textSource != AccessibilityTextSource::Summary)
            return text.text;
    }
    if (object.role() == AccessibilityRole::StaticText)
        return object.stringValue();
    return { };
}

static bool isCheckableHaiku(AccessibilityRole role)
{
    switch (role) {
    case AccessibilityRole::Checkbox:
    case AccessibilityRole::RadioButton:
    case AccessibilityRole::Switch:
    case AccessibilityRole::MenuItemCheckbox:
    case AccessibilityRole::MenuItemRadio:
    case AccessibilityRole::ToggleButton:
        return true;
    default:
        return false;
    }
}

static bool isSelectableHaiku(AccessibilityRole role)
{
    switch (role) {
    case AccessibilityRole::ListBoxOption:
    case AccessibilityRole::MenuListOption:
    case AccessibilityRole::Tab:
    case AccessibilityRole::Row:
    case AccessibilityRole::TreeItem:
    case AccessibilityRole::GridCell:
        return true;
    default:
        return false;
    }
}

static bool isPressableHaiku(AXCoreObject& object)
{
    switch (object.role()) {
    case AccessibilityRole::Button:
    case AccessibilityRole::ToggleButton:
    case AccessibilityRole::PopUpButton:
    case AccessibilityRole::Link:
    case AccessibilityRole::MenuItem:
    case AccessibilityRole::MenuItemCheckbox:
    case AccessibilityRole::MenuItemRadio:
    case AccessibilityRole::Summary:
    case AccessibilityRole::Tab:
        return true;
    default:
        return isCheckableHaiku(object.role());
    }
}

static uint64_t accessibleStatesHaiku(AXCoreObject& object)
{
    uint64_t states = 0;
    auto role = object.role();
    if (object.canSetFocusAttribute())
        states |= AccessibleHaiku::StateFocusable;
    if (object.isFocused())
        states |= AccessibleHaiku::StateFocused;
    if (!object.isEnabled())
        states |= AccessibleHaiku::StateDisabled;
    if (isCheckableHaiku(role)) {
        states |= AccessibleHaiku::StateCheckable;
        auto value = object.checkboxOrRadioValue();
        if (value == AccessibilityButtonState::On)
            states |= AccessibleHaiku::StateChecked;
        else if (value == AccessibilityButtonState::Mixed)
            states |= AccessibleHaiku::StateMixed;
    }
    if (object.isPressed())
        states |= AccessibleHaiku::StatePressed;
    if (isSelectableHaiku(role))
        states |= AccessibleHaiku::StateSelectable;
    if (object.isSelected())
        states |= AccessibleHaiku::StateSelected;
    if (object.isMultiSelectable())
        states |= AccessibleHaiku::StateMultiSelectable;
    if (object.supportsExpanded()) {
        states |= AccessibleHaiku::StateExpandable;
        if (object.isExpanded())
            states |= AccessibleHaiku::StateExpanded;
    }
    if (object.isTextControl())
        states |= object.canSetValueAttribute() ? AccessibleHaiku::StateEditable : AccessibleHaiku::StateReadOnly;
    if (object.isSecureField())
        states |= AccessibleHaiku::StateProtected;
    if (object.isOffScreen())
        states |= AccessibleHaiku::StateOffscreen;
    if (object.isRequired())
        states |= AccessibleHaiku::StateRequired;
    if (auto invalid = object.invalidStatusIncludingInferred(); !invalid.isEmpty() && invalid != "false"_s)
        states |= AccessibleHaiku::StateInvalid;
    if (object.hasPopup())
        states |= AccessibleHaiku::StateHasPopup;
    if (object.isVisited())
        states |= AccessibleHaiku::StateVisited;
    return states;
}

static uint32_t accessibleActionsHaiku(AXCoreObject& object)
{
    uint32_t actions = AccessibleHaiku::ActionScrollTo;
    if (isPressableHaiku(object))
        actions |= AccessibleHaiku::ActionPress;
    if (object.canSetFocusAttribute())
        actions |= AccessibleHaiku::ActionFocus;
    if (object.role() == AccessibilityRole::Slider || object.role() == AccessibilityRole::SpinButton)
        actions |= AccessibleHaiku::ActionIncrement | AccessibleHaiku::ActionDecrement;
    if (isSelectableHaiku(object.role()))
        actions |= AccessibleHaiku::ActionSelect;
    if (object.supportsExpanded())
        actions |= AccessibleHaiku::ActionExpand | AccessibleHaiku::ActionCollapse;
    return actions;
}

static Ref<JSON::Object> accessibleNodeHaiku(AXCoreObject& object, uint64_t parent)
{
    auto node = JSON::Object::create();
    node->setDouble("id"_s, object.objectID().toUInt64());
    node->setDouble("parent"_s, parent);
    node->setString("role"_s, roleToString(object.role()));
    auto name = accessibleNameHaiku(object);
    if (!name.isEmpty())
        node->setString("name"_s, name);
    auto description = accessibleDescriptionHaiku(object);
    if (!description.isEmpty() && description != name)
        node->setString("description"_s, description);
    // A password field's text is never exposed.
    if (!object.isSecureField() && object.role() != AccessibilityRole::StaticText && object.role() != AccessibilityRole::Link) {
        auto value = object.stringValue();
        // A slider or progress bar says its aria-valuetext, or its number.
        if (value.isEmpty() && object.supportsRangeValue()) {
            value = object.valueDescription();
            if (value.isEmpty())
                value = String::number(object.valueForRange());
        }
        if (!value.isEmpty() && value != name)
            node->setString("value"_s, value);
    }
    if (object.supportsRangeValue()) {
        auto range = JSON::Array::create();
        range->pushDouble(object.valueForRange());
        range->pushDouble(object.minValueForRange());
        range->pushDouble(object.maxValueForRange());
        node->setArray("range"_s, WTF::move(range));
    }
    node->setDouble("states"_s, accessibleStatesHaiku(object));
    node->setInteger("actions"_s, accessibleActionsHaiku(object));
    if (unsigned level = object.headingLevel())
        node->setInteger("level"_s, level);
    if (object.isLink()) {
        auto url = object.url();
        if (url.isValid())
            node->setString("url"_s, url.string());
    }
    // In the view's coordinates: the page's root view, which is the
    // BWebKitView's.
    auto rect = snappedIntRect(object.elementRect());
    if (RefPtr view = object.documentFrameView())
        rect = view->contentsToRootView(rect);
    auto frame = JSON::Array::create();
    frame->pushInteger(rect.x());
    frame->pushInteger(rect.y());
    frame->pushInteger(rect.width());
    frame->pushInteger(rect.height());
    node->setArray("frame"_s, WTF::move(frame));
    // The focused text field's caret, in UTF-8 bytes as air/OS counts them,
    // so that the screen reader can follow it; a password field's length.
    if (object.isTextControl() && object.isFocused()) {
        auto value = object.isSecureField() ? String() : object.stringValue();
        auto range = object.selectedTextRange();
        auto offset = [&](unsigned position) -> int {
            if (object.isSecureField())
                return position;
            return makeUTF8CString(value.substring(0, position)).length();
        };
        auto selection = JSON::Array::create();
        selection->pushInteger(offset(range.location));
        selection->pushInteger(offset(range.location + range.length));
        node->setArray("selection"_s, WTF::move(selection));
        if (object.isSecureField())
            node->setInteger("length"_s, object.stringValue().length());
    }
    return node;
}

// The frame's scroll area holds the document and its scroll bars; the
// document is what the screen reader reads (and the view is its scroll
// area), so it stands for both.
static RefPtr<AXCoreObject> documentObjectHaiku(AXCoreObject* object)
{
    if (!object || object->role() != AccessibilityRole::ScrollArea)
        return object;
    for (auto& child : object->unignoredChildren()) {
        if (child->role() == AccessibilityRole::WebArea)
            return child.ptr();
    }
    return object;
}

// A live region's text, as a screen reader would read it.
static String liveRegionTextHaiku(AXCoreObject& region)
{
    TextUnderElementMode mode;
    mode.includeFocusableContent = true;
    mode.descendIntoContainers = DescendIntoContainers::Yes;
    auto text = region.textUnderElement(mode);
    if (text.isEmpty())
        text = accessibleNameHaiku(region);
    return text.simplifyWhiteSpace(isASCIIWhitespace);
}

void WebPage::accessibilityTreeHaiku(bool enabled, CompletionHandler<void(String&&)>&& completionHandler)
{
    if (!enabled) {
        m_accessibilityBridgeHaiku = false;
        m_accessibilityLiveRegionTextHaiku.clear();
        m_accessibilityAnnouncementHaiku = { };
        m_accessibilityDirtyNodesHaiku.clear();
        m_accessibilityDirtyChildrenHaiku.clear();
        m_accessibilityFocusChangedHaiku = false;
        m_accessibilityCaretMovedHaiku = false;
        m_accessibilityTreeChangedHaiku = false;
        // Only what this turned on: the developer tools may want it too.
        if (std::exchange(m_accessibilityEnabledByBridgeHaiku, false) && AXObjectCache::accessibilityEnabled())
            AXObjectCache::disableAccessibilityForTesting();
        return completionHandler({ });
    }
    m_accessibilityBridgeHaiku = true;
    if (!AXObjectCache::accessibilityEnabled()) {
        AXObjectCache::enableAccessibility();
        m_accessibilityEnabledByBridgeHaiku = true;
    }

    auto start = MonotonicTime::now();
    RefPtr frame = mainWebFrame().coreLocalFrame();
    auto* cache = accessibilityCacheHaiku(*this);
    RefPtr<AXCoreObject> root = documentObjectHaiku(frame && cache ? cache->rootObjectForFrame(*frame) : nullptr);
    if (!root) {
        if (accessibilityTraceHaiku())
            fprintf(stderr, "Summit accessibility: no tree (frame %d cache %d)\n", !!frame, !!cache);
        return completionHandler({ });
    }

    RefPtr page = corePage();
    RefPtr<AXCoreObject> focused = documentObjectHaiku(page ? cache->focusedObjectForPage(page.get()) : nullptr);
    auto nodes = JSON::Array::create();
    // The children lists sent, by node: a cut-off tree gets the path to the
    // focus added.
    HashMap<uint64_t, Ref<JSON::Array>> childLists;
    // Breadth first, so that a cut-off keeps the page's outline.
    Deque<std::pair<Ref<AXCoreObject>, uint64_t>> queue;
    queue.append({ *root, 0 });
    unsigned count = 0;
    while (!queue.isEmpty() && count < maximumAccessibilityNodesHaiku) {
        auto [object, parent] = queue.takeFirst();
        auto node = accessibleNodeHaiku(object, parent);
        // What live regions say when the screen reader starts listening is
        // not news.
        if (object->supportsLiveRegion()) {
            uint64_t identifier = object->objectID().toUInt64();
            if (!m_accessibilityLiveRegionTextHaiku.contains(identifier) && m_accessibilityLiveRegionTextHaiku.size() < 500)
                m_accessibilityLiveRegionTextHaiku.set(identifier, liveRegionTextHaiku(object));
        }
        auto children = JSON::Array::create();
        for (auto& child : object->unignoredChildren()) {
            if (count + queue.size() >= maximumAccessibilityNodesHaiku)
                break;
            children->pushDouble(child->objectID().toUInt64());
            queue.append({ child, object->objectID().toUInt64() });
        }
        node->setArray("children"_s, children.copyRef());
        childLists.add(object->objectID().toUInt64(), WTF::move(children));
        nodes->pushObject(WTF::move(node));
        ++count;
    }
    bool truncated = !queue.isEmpty() || count >= maximumAccessibilityNodesHaiku;

    // Where the tree was cut off before the focus, the way down to it.
    if (truncated && focused && !childLists.contains(focused->objectID().toUInt64())) {
        Vector<Ref<AXCoreObject>> path;
        RefPtr<AXCoreObject> ancestor = focused;
        while (ancestor && !childLists.contains(ancestor->objectID().toUInt64()) && path.size() < 200) {
            path.append(*ancestor);
            ancestor = ancestor->parentObjectUnignored();
        }
        if (ancestor && childLists.contains(ancestor->objectID().toUInt64())) {
            uint64_t parent = ancestor->objectID().toUInt64();
            childLists.get(parent)->pushDouble(path.last()->objectID().toUInt64());
            for (size_t i = path.size(); i--;) {
                auto node = accessibleNodeHaiku(path[i], parent);
                auto children = JSON::Array::create();
                if (i)
                    children->pushDouble(path[i - 1]->objectID().toUInt64());
                node->setArray("children"_s, WTF::move(children));
                nodes->pushObject(WTF::move(node));
                parent = path[i]->objectID().toUInt64();
            }
        }
    }

    auto tree = JSON::Object::create();
    tree->setArray("nodes"_s, WTF::move(nodes));
    if (truncated)
        tree->setBoolean("truncated"_s, true);
    if (RefPtr document = frame->document())
        tree->setString("title"_s, document->title());
    if (focused) {
        m_accessibilityFocusSentHaiku = focused->objectID().toUInt64();
        tree->setDouble("focus"_s, m_accessibilityFocusSentHaiku);
    }
    auto json = tree->toJSONString();
    m_accessibilityTreeCostHaiku = MonotonicTime::now() - start;
    if (accessibilityTraceHaiku())
        fprintf(stderr, "Summit accessibility: tree of %u nodes, %u characters in %.1f ms\n", count, json.length(), m_accessibilityTreeCostHaiku.milliseconds());
    completionHandler(WTF::move(json));
}

// The inspector turns accessibility off as it goes when it turned it on,
// which it may have done before the screen reader started listening.
void WebPage::accessibilityAfterInspectorHaiku()
{
    if (!m_accessibilityBridgeHaiku || AXObjectCache::accessibilityEnabled())
        return;
    AXObjectCache::enableAccessibility();
    m_accessibilityEnabledByBridgeHaiku = true;
    accessibilityChangedHaiku(0, AccessibilityChangeHaiku::Tree);
}

void WebPage::accessibilityActionHaiku(uint64_t node, uint32_t action)
{
    if (!m_accessibilityBridgeHaiku || !AXID::isValidIdentifier(node))
        return;
    auto* cache = accessibilityCacheHaiku(*this);
    RefPtr object = cache ? cache->objectForID(AXID { node }) : nullptr;
    if (!object)
        return;
    switch (action) {
    case AccessibleHaiku::ActionPress:
        object->press();
        break;
    case AccessibleHaiku::ActionFocus:
        object->setFocused(true);
        break;
    case AccessibleHaiku::ActionIncrement:
        object->increment();
        break;
    case AccessibleHaiku::ActionDecrement:
        object->decrement();
        break;
    case AccessibleHaiku::ActionSelect:
        object->setSelected(true);
        break;
    case AccessibleHaiku::ActionExpand:
        object->setIsExpanded(true);
        break;
    case AccessibleHaiku::ActionCollapse:
        object->setIsExpanded(false);
        break;
    case AccessibleHaiku::ActionScrollTo:
        object->scrollToMakeVisible();
        break;
    default:
        break;
    }
}

void WebPage::accessibilityLiveRegionHaiku(AccessibilityObject& region, bool created)
{
    if (!m_accessibilityBridgeHaiku)
        return;
    auto status = region.liveRegionStatus();
    if (!AXCoreObject::liveRegionStatusIsEnabled(AtomString { status }))
        return;
    uint64_t identifier = region.objectID().toUInt64();
    auto text = liveRegionTextHaiku(region);
    if (m_accessibilityLiveRegionTextHaiku.size() > 500)
        m_accessibilityLiveRegionTextHaiku.clear();
    auto previous = m_accessibilityLiveRegionTextHaiku.get(identifier);
    m_accessibilityLiveRegionTextHaiku.set(identifier, text);

    // A region's first content is not news, except an alert's.
    bool alert = region.role() == AccessibilityRole::ApplicationAlert || region.role() == AccessibilityRole::ApplicationAlertDialog;
    if (created && !alert)
        return;
    if (text.isEmpty() || text == previous)
        return;
    // What was added at either end, unless the region asks to be read whole.
    String announcement = text;
    if (!region.liveRegionAtomic() && !previous.isEmpty()) {
        if (text.startsWith(previous))
            announcement = text.substring(previous.length()).trim(isASCIIWhitespace);
        else if (text.endsWith(previous))
            announcement = text.left(text.length() - previous.length()).trim(isASCIIWhitespace);
    }
    if (announcement.isEmpty())
        return;
    if (m_accessibilityAnnouncementHaiku.length() > 2000)
        return;
    if (!m_accessibilityAnnouncementHaiku.isEmpty())
        m_accessibilityAnnouncementHaiku = makeString(m_accessibilityAnnouncementHaiku, '\n', announcement);
    else
        m_accessibilityAnnouncementHaiku = WTF::move(announcement);
    if (equalLettersIgnoringASCIICase(status, "assertive"_s))
        m_accessibilityAnnouncementAssertiveHaiku = true;
    accessibilityChangedHaiku(identifier, AccessibilityChangeHaiku::Announcement);
}

void WebPage::accessibilityChangedHaiku(uint64_t node, AccessibilityChangeHaiku change)
{
    if (!m_accessibilityBridgeHaiku)
        return;
    switch (change) {
    case AccessibilityChangeHaiku::Tree:
        m_accessibilityTreeChangedHaiku = true;
        break;
    case AccessibilityChangeHaiku::Node:
        if (node)
            m_accessibilityDirtyNodesHaiku.add(node);
        break;
    case AccessibilityChangeHaiku::Children:
        if (node)
            m_accessibilityDirtyChildrenHaiku.add(node);
        break;
    case AccessibilityChangeHaiku::Focus:
        m_accessibilityFocusChangedHaiku = true;
        break;
    case AccessibilityChangeHaiku::Caret:
        m_accessibilityCaretMovedHaiku = true;
        break;
    case AccessibilityChangeHaiku::Announcement:
        break;
    }

    if (change == AccessibilityChangeHaiku::Tree) {
        if (std::exchange(m_accessibilityTreeQueuedHaiku, true))
            return;
        auto delay = std::clamp(m_accessibilityTreeCostHaiku * 10, Seconds { 150_ms }, Seconds { 2_s });
        RunLoop::mainSingleton().dispatchAfter(delay, [weakThis = WeakPtr { *this }] {
            RefPtr page = weakThis.get();
            if (!page)
                return;
            page->m_accessibilityTreeQueuedHaiku = false;
            if (page->m_accessibilityBridgeHaiku && std::exchange(page->m_accessibilityTreeChangedHaiku, false))
                page->sendAccessibilityChangesHaiku(true);
        });
        return;
    }
    if (std::exchange(m_accessibilityNodesQueuedHaiku, true))
        return;
    RunLoop::mainSingleton().dispatchAfter(30_ms, [weakThis = WeakPtr { *this }] {
        RefPtr page = weakThis.get();
        if (!page)
            return;
        page->m_accessibilityNodesQueuedHaiku = false;
        if (page->m_accessibilityBridgeHaiku)
            page->sendAccessibilityChangesHaiku(false);
    });
}

// The nodes that changed by themselves (with the focus, if it moved), or
// that the tree changed.
void WebPage::sendAccessibilityChangesHaiku(bool treeChanged)
{
    uint64_t focus = 0;
    String nodesJSON;
    if (!treeChanged) {
        auto* cache = accessibilityCacheHaiku(*this);
        RefPtr page = corePage();
        RefPtr<AXCoreObject> focused = documentObjectHaiku(cache && page ? cache->focusedObjectForPage(page.get()) : nullptr);
        auto dirty = std::exchange(m_accessibilityDirtyNodesHaiku, { });
        if (std::exchange(m_accessibilityFocusChangedHaiku, false) && focused) {
            focus = focused->objectID().toUInt64();
            // The node that lost the focus says so too.
            if (m_accessibilityFocusSentHaiku)
                dirty.add(m_accessibilityFocusSentHaiku);
            m_accessibilityFocusSentHaiku = focus;
            dirty.add(focus);
        }
        if (std::exchange(m_accessibilityCaretMovedHaiku, false) && focused)
            dirty.add(focused->objectID().toUInt64());
        for (auto identifier : std::exchange(m_accessibilityDirtyChildrenHaiku, { })) {
            RefPtr object = cache ? cache->objectForID(AXID { identifier }) : nullptr;
            if (!object)
                continue;
            dirty.add(identifier);
            for (auto& child : object->unignoredChildren()) {
                if (dirty.size() >= 500)
                    break;
                dirty.add(child->objectID().toUInt64());
            }
        }
        if (cache && !dirty.isEmpty()) {
            auto nodes = JSON::Array::create();
            for (auto identifier : dirty) {
                RefPtr object = AXID::isValidIdentifier(identifier) ? cache->objectForID(AXID { identifier }) : nullptr;
                if (object && !object->isIgnored())
                    nodes->pushObject(accessibleNodeHaiku(*object, 0));
            }
            if (nodes->length()) {
                auto changes = JSON::Object::create();
                changes->setArray("nodes"_s, WTF::move(nodes));
                nodesJSON = changes->toJSONString();
            }
        }
    }
    auto announcement = std::exchange(m_accessibilityAnnouncementHaiku, { });
    bool assertive = std::exchange(m_accessibilityAnnouncementAssertiveHaiku, false);
    if (!treeChanged && !focus && nodesJSON.isEmpty() && announcement.isEmpty())
        return;
    if (accessibilityTraceHaiku())
        fprintf(stderr, "Summit accessibility: %s, %u characters of nodes, focus %llu\n", treeChanged ? "tree changed" : "nodes changed", nodesJSON.length(), static_cast<unsigned long long>(focus));
    send(Messages::WebPageProxy::AccessibilityChangedHaiku(focus, announcement, assertive, nodesJSON, treeChanged));
}

} // namespace WebKit
