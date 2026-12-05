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

#include "config.h"
#include "AccessibilityMirrorHaiku.h"

#include "WebViewStateHaiku.h"
#include <Message.h>
#include <View.h>
#include <cstdio>
#include <cstdlib>
#include <wtf/JSONValues.h>
#include <wtf/text/WTFString.h>

#if __has_include(<private/interface/Accessible.h>)
#include <private/interface/Accessible.h>
#include <private/interface/AccessibilityProtocol.h>
#include <Window.h>
#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <vector>
#define HAVE_ACCESSIBLE_HAIKU 1
#endif

namespace WebKit {

#if HAVE_ACCESSIBLE_HAIKU

namespace {

// WebCore's role names (roleToString()) as air/OS's roles. Landmarks keep
// their kind as the "landmark" property.
accessible_role roleFromName(const BString& name)
{
    struct Entry {
        const char* name;
        accessible_role role;
    };
    static constexpr Entry entries[] = {
        { "Button", B_ACCESSIBLE_ROLE_BUTTON }, { "ToggleButton", B_ACCESSIBLE_ROLE_TOGGLE_BUTTON },
        { "Checkbox", B_ACCESSIBLE_ROLE_CHECK_BOX }, { "Switch", B_ACCESSIBLE_ROLE_CHECK_BOX },
        { "RadioButton", B_ACCESSIBLE_ROLE_RADIO_BUTTON }, { "TextField", B_ACCESSIBLE_ROLE_TEXT_FIELD },
        { "SearchField", B_ACCESSIBLE_ROLE_TEXT_FIELD }, { "TextArea", B_ACCESSIBLE_ROLE_TEXT_AREA },
        { "Slider", B_ACCESSIBLE_ROLE_SLIDER }, { "SpinButton", B_ACCESSIBLE_ROLE_SPIN_BUTTON },
        { "PopUpButton", B_ACCESSIBLE_ROLE_POP_UP_BUTTON }, { "ComboBox", B_ACCESSIBLE_ROLE_COMBO_BOX },
        { "Link", B_ACCESSIBLE_ROLE_LINK }, { "Heading", B_ACCESSIBLE_ROLE_HEADING },
        { "StaticText", B_ACCESSIBLE_ROLE_LABEL }, { "Label", B_ACCESSIBLE_ROLE_LABEL },
        { "Paragraph", B_ACCESSIBLE_ROLE_PARAGRAPH }, { "Image", B_ACCESSIBLE_ROLE_IMAGE },
        { "Figure", B_ACCESSIBLE_ROLE_IMAGE }, { "Canvas", B_ACCESSIBLE_ROLE_CANVAS },
        { "List", B_ACCESSIBLE_ROLE_LIST }, { "ListBox", B_ACCESSIBLE_ROLE_LIST },
        { "DescriptionList", B_ACCESSIBLE_ROLE_LIST }, { "Directory", B_ACCESSIBLE_ROLE_LIST },
        { "ListItem", B_ACCESSIBLE_ROLE_LIST_ITEM }, { "ListBoxOption", B_ACCESSIBLE_ROLE_LIST_ITEM },
        { "MenuListOption", B_ACCESSIBLE_ROLE_LIST_ITEM }, { "Table", B_ACCESSIBLE_ROLE_TABLE },
        { "Grid", B_ACCESSIBLE_ROLE_TABLE }, { "TreeGrid", B_ACCESSIBLE_ROLE_TABLE },
        { "Row", B_ACCESSIBLE_ROLE_ROW }, { "Cell", B_ACCESSIBLE_ROLE_CELL }, { "GridCell", B_ACCESSIBLE_ROLE_CELL },
        { "ColumnHeader", B_ACCESSIBLE_ROLE_COLUMN_HEADER }, { "RowHeader", B_ACCESSIBLE_ROLE_COLUMN_HEADER },
        { "Tree", B_ACCESSIBLE_ROLE_TREE }, { "TreeItem", B_ACCESSIBLE_ROLE_TREE_ITEM },
        { "TabList", B_ACCESSIBLE_ROLE_TAB_LIST }, { "Tab", B_ACCESSIBLE_ROLE_TAB },
        { "TabPanel", B_ACCESSIBLE_ROLE_TAB_PANEL }, { "Menu", B_ACCESSIBLE_ROLE_MENU },
        { "MenuListPopup", B_ACCESSIBLE_ROLE_MENU }, { "MenuBar", B_ACCESSIBLE_ROLE_MENU_BAR },
        { "MenuItem", B_ACCESSIBLE_ROLE_MENU_ITEM }, { "MenuItemCheckbox", B_ACCESSIBLE_ROLE_MENU_ITEM },
        { "MenuItemRadio", B_ACCESSIBLE_ROLE_MENU_ITEM }, { "ApplicationDialog", B_ACCESSIBLE_ROLE_DIALOG },
        { "ApplicationAlertDialog", B_ACCESSIBLE_ROLE_ALERT }, { "ApplicationAlert", B_ACCESSIBLE_ROLE_ALERT },
        { "Form", B_ACCESSIBLE_ROLE_FORM }, { "MathElement", B_ACCESSIBLE_ROLE_MATH },
        { "DocumentMath", B_ACCESSIBLE_ROLE_MATH }, { "ProgressIndicator", B_ACCESSIBLE_ROLE_PROGRESS_BAR },
        { "Meter", B_ACCESSIBLE_ROLE_PROGRESS_BAR }, { "WebArea", B_ACCESSIBLE_ROLE_DOCUMENT },
        { "Document", B_ACCESSIBLE_ROLE_DOCUMENT }, { "DocumentArticle", B_ACCESSIBLE_ROLE_ARTICLE },
        { "Toolbar", B_ACCESSIBLE_ROLE_TOOL_BAR }, { "ScrollBar", B_ACCESSIBLE_ROLE_SCROLL_BAR },
        { "HorizontalRule", B_ACCESSIBLE_ROLE_SEPARATOR }, { "Splitter", B_ACCESSIBLE_ROLE_SEPARATOR },
        { "ColorWell", B_ACCESSIBLE_ROLE_COLOR_PICKER }, { "ApplicationStatus", B_ACCESSIBLE_ROLE_STATUS_BAR },
        { "UserInterfaceTooltip", B_ACCESSIBLE_ROLE_TOOL_TIP },
    };
    for (auto& entry : entries) {
        if (name == entry.name)
            return entry.role;
    }
    if (name.StartsWith("Landmark"))
        return B_ACCESSIBLE_ROLE_LANDMARK;
    return B_ACCESSIBLE_ROLE_GROUP;
}

uint64 identifierOf(const JSON::Object& object, const char* key)
{
    auto value = object.getDouble(String::fromLatin1(key));
    return value && *value >= 0 ? static_cast<uint64>(*value) : 0;
}

BString stringOf(const JSON::Object& object, const char* key)
{
    return BString(makeUTF8CString(object.getString(String::fromLatin1(key))).legacyCStringPointer());
}

class Mirror;

// What a node said in the previous tree: changes become events.
struct NodeSnapshot {
    BString name;
    BString value;
    uint64 states { 0 };
    bool hasRange { false };
    double range[3] { 0, 0, 0 };
    int32 selection[2] { -1, -1 };
    int32 length { 0 };
};

struct PendingEvent {
    uint64 node;
    accessible_event event;
    BMessage details;
};

// Text events carry at most this much of the text (as air/OS's own views).
constexpr int32 maximumEventText = 1024;

bool isContinuationByte(char byte)
{
    return (static_cast<uint8>(byte) & 0xc0) == 0x80;
}

// Bytes [start, end) of text, not splitting a character, and at most
// maximumEventText long.
BString utf8Part(const BString& text, int32 start, int32 end)
{
    start = std::clamp<int32>(start, 0, text.Length());
    end = std::clamp<int32>(end, start, text.Length());
    if (end - start > maximumEventText) {
        end = start + maximumEventText;
        while (end > start && isContinuationByte(text.String()[end]))
            end--;
    }
    BString part;
    text.CopyInto(part, start, end - start);
    return part;
}

// One node of the page's tree, as the system's interface asks about it.
class MirrorNode final : public BAccessible {
public:
    MirrorNode(Mirror& mirror, uint64 identifier)
        : fMirror(mirror)
        , fIdentifier(identifier)
    {
    }

    // From the page's tree (Mirror::treeArrived); whether its children
    // changed. UpdateFields: from a changed node alone, which keeps its
    // place in the tree.
    bool Update(const JSON::Object&);
    void UpdateFields(const JSON::Object&);
    uint64 Identifier() const { return fIdentifier; }
    uint64 ParentIdentifier() const { return fParent; }
    std::vector<uint64>& Children() { return fChildren; }

    accessible_role Role() const override;
    BString Name() const override { return fName; }
    BString Description() const override { return fDescription; }
    BString Value() const override { return fValue; }
    bool GetRange(double& value, double& minimum, double& maximum) const override;
    uint64 States() const override { return fStates; }
    BRect Frame() const override;
    BAccessible* Parent() const override;
    int32 CountChildren() const override;
    BAccessible* ChildAt(int32 index) const override;
    uint32 Actions() const override { return fActions; }
    status_t PerformAction(accessible_action) override;
    bool GetTextSelection(int32& start, int32& end) const override;
    BString Text(int32 start, int32 end) const override;
    void AddProperties(BMessage&) const override;

    NodeSnapshot Snapshot() const
    {
        NodeSnapshot snapshot { fName, fValue, fStates, fHasRange, { fRange[0], fRange[1], fRange[2] }, { fSelection[0], fSelection[1] }, fLength };
        return snapshot;
    }

private:
    friend class Mirror;
    Mirror& fMirror;
    const uint64 fIdentifier;
    uint64 fParent { 0 };
    BString fRole;
    BString fName;
    BString fDescription;
    BString fValue;
    BString fURL;
    uint64 fStates { 0 };
    uint32 fActions { 0 };
    int32 fLevel { 0 };
    bool fHasRange { false };
    double fRange[3] { 0, 0, 0 };
    BRect fFrame;
    // The focused text field's selection (UTF-8 bytes), and a password
    // field's length in characters.
    int32 fSelection[2] { -1, -1 };
    int32 fLength { 0 };
    std::vector<uint64> fChildren;
};

class Mirror final : public AccessibilityMirrorHaiku {
public:
    Mirror(BView& view, std::shared_ptr<WebViewStateHaiku> state)
        : fView(view)
        , fState(std::move(state))
        , fRoot(*this, 0)
    {
        BAccessible::Attach(&fView, &fRoot);
    }

    ~Mirror() override
    {
        BAccessible::Detach(&fView);
        Clear();
        if (fRequested)
            Send(true);
    }

    void treeArrived(const BMessage&) override;
    void changed(const BMessage&) override;

    MirrorNode* Node(uint64 identifier) const
    {
        if (identifier == fRootIdentifier)
            return const_cast<MirrorNode*>(&fRoot);
        auto found = fNodes.find(identifier);
        return found == fNodes.end() ? nullptr : found->second.get();
    }
    bool IsRoot(const MirrorNode& node) const { return &node == &fRoot; }
    BAccessible* Root() const { return const_cast<MirrorNode*>(&fRoot); }
    BView& View() const { return fView; }

    // The screen reader looked at the page before its tree came: ask for it.
    void Wanted() const
    {
        if (!fRequested)
            const_cast<Mirror*>(this)->Request();
    }

    void Perform(uint64 identifier, accessible_action action)
    {
        BMessage message(viewAccessibilityActionHaiku);
        // The root's own object stands for the page's root node.
        message.AddUInt64("node", identifier ? identifier : fRootIdentifier);
        message.AddUInt32("action", action);
        if (auto state = fState.lock())
            dispatchViewMessageHaiku(std::move(state), std::move(message));
    }

private:
    void Request()
    {
        if (fInFlight) {
            fStale = true;
            return;
        }
        fRequested = true;
        fInFlight = true;
        Send(false);
    }

    void Send(bool off)
    {
        BMessage message(viewAccessibilityRequestHaiku);
        if (off)
            message.AddBool("off", true);
        else
            message.AddUInt32("generation", ++fGeneration);
        if (auto state = fState.lock())
            dispatchViewMessageHaiku(std::move(state), std::move(message));
    }

    bool NodesChanged(const char* json);
    void Compare(MirrorNode&, const NodeSnapshot&, std::vector<PendingEvent>&);
    BMessage CaretDetails(const MirrorNode&);
    void Focused(MirrorNode&);
    void CompareText(MirrorNode&, const NodeSnapshot&, std::vector<PendingEvent>&);

    void Clear()
    {
        fNodes.clear();
        fRoot.fChildren.clear();
        fRootIdentifier = 0;
        fFocus = 0;
    }

    BView& fView;
    // Weak: the state holds this.
    std::weak_ptr<WebViewStateHaiku> fState;
    MirrorNode fRoot;
    uint64 fRootIdentifier { 0 };
    std::map<uint64, std::unique_ptr<MirrorNode>> fNodes;
    bool fRequested { false };
    bool fInFlight { false };
    bool fStale { false };
    // Requests are counted; answers to those before the last reset (of
    // the document before) are dropped.
    uint32 fGeneration { 0 };
    uint32 fFirstCurrentGeneration { 0 };
    // The page's tree was too large to send whole.
    bool fTruncated { false };
    uint64 fFocus { 0 };
    uint64 fPendingFocus { 0 };
};

void MirrorNode::UpdateFields(const JSON::Object& node)
{
    fRole = stringOf(node, "role");
    fName = stringOf(node, "name");
    fDescription = stringOf(node, "description");
    fValue = stringOf(node, "value");
    fURL = stringOf(node, "url");
    fStates = identifierOf(node, "states");
    fActions = static_cast<uint32>(node.getInteger("actions"_s).value_or(0));
    fLevel = node.getInteger("level"_s).value_or(0);
    fHasRange = false;
    if (auto range = node.getArray("range"_s); range && range->length() == 3) {
        for (unsigned i = 0; i < 3; ++i)
            fRange[i] = range->get(i)->asDouble().value_or(0);
        fHasRange = true;
    }
    fSelection[0] = fSelection[1] = -1;
    if (auto selection = node.getArray("selection"_s); selection && selection->length() == 2) {
        for (unsigned i = 0; i < 2; ++i)
            fSelection[i] = selection->get(i)->asInteger().value_or(-1);
    }
    fLength = node.getInteger("length"_s).value_or(0);
    fFrame = BRect();
    if (auto frame = node.getArray("frame"_s); frame && frame->length() == 4) {
        int values[4];
        for (unsigned i = 0; i < 4; ++i)
            values[i] = frame->get(i)->asInteger().value_or(0);
        if (values[2] > 0 && values[3] > 0)
            fFrame = BRect(values[0], values[1], values[0] + values[2] - 1, values[1] + values[3] - 1);
    }
}

bool MirrorNode::Update(const JSON::Object& node)
{
    fParent = identifierOf(node, "parent");
    UpdateFields(node);
    std::vector<uint64> children;
    if (auto list = node.getArray("children"_s)) {
        for (unsigned i = 0; i < list->length(); ++i) {
            auto child = list->get(i)->asDouble();
            if (child && *child > 0)
                children.push_back(static_cast<uint64>(*child));
        }
    }
    if (children == fChildren)
        return false;
    fChildren = std::move(children);
    return true;
}

accessible_role MirrorNode::Role() const
{
    if (fMirror.IsRoot(*this))
        return B_ACCESSIBLE_ROLE_DOCUMENT;
    return roleFromName(fRole);
}

bool MirrorNode::GetRange(double& value, double& minimum, double& maximum) const
{
    if (!fHasRange)
        return false;
    value = fRange[0];
    minimum = fRange[1];
    maximum = fRange[2];
    return true;
}

BRect MirrorNode::Frame() const
{
    BView& view = fMirror.View();
    if (fMirror.IsRoot(*this) || !fFrame.IsValid())
        return fMirror.IsRoot(*this) ? view.ConvertToScreen(view.Bounds()) : BRect();
    return view.ConvertToScreen(fFrame);
}

BAccessible* MirrorNode::Parent() const
{
    if (fMirror.IsRoot(*this))
        return nullptr;
    MirrorNode* parent = fMirror.Node(fParent);
    return parent ? static_cast<BAccessible*>(parent) : fMirror.Root();
}

int32 MirrorNode::CountChildren() const
{
    if (fMirror.IsRoot(*this))
        fMirror.Wanted();
    return static_cast<int32>(fChildren.size());
}

BAccessible* MirrorNode::ChildAt(int32 index) const
{
    if (index < 0 || static_cast<size_t>(index) >= fChildren.size())
        return nullptr;
    return fMirror.Node(fChildren[index]);
}

status_t MirrorNode::PerformAction(accessible_action action)
{
    if (!(fActions & action) && !fMirror.IsRoot(*this))
        return B_NOT_SUPPORTED;
    fMirror.Perform(fIdentifier, action);
    return B_OK;
}

bool MirrorNode::GetTextSelection(int32& start, int32& end) const
{
    if (fSelection[0] < 0)
        return false;
    start = fSelection[0];
    end = fSelection[1];
    return true;
}

BString MirrorNode::Text(int32 start, int32 end) const
{
    if (fStates & B_ACCESSIBLE_STATE_PROTECTED)
        return BString();
    return utf8Part(fValue, start, end);
}

void MirrorNode::AddProperties(BMessage& message) const
{
    if (fLevel > 0)
        message.AddInt32("level", fLevel);
    if (fURL.Length())
        message.AddString("url", fURL);
    if (fRole.StartsWith("Landmark"))
        message.AddString("landmark", fRole.String() + strlen("Landmark"));
}

void Mirror::treeArrived(const BMessage& message)
{
    bigtime_t start = system_time();
    fInFlight = false;
    const char* json = nullptr;
    if (message.FindString("json", &json) != B_OK)
        return;
    if (message.GetUInt32("generation", 0) < fFirstCurrentGeneration) {
        if (fStale) {
            fStale = false;
            Request();
        }
        return;
    }
    auto parsed = JSON::Value::parseJSON(String::fromUTF8(json));
    auto tree = parsed ? parsed->asObject() : nullptr;
    auto nodes = tree ? tree->getArray("nodes"_s) : nullptr;
    if (!nodes || !nodes->length()) {
        if (getenv("SUMMIT_AX_TRACE"))
            fprintf(stderr, "Summit accessibility: no tree (%zu bytes)\n", strlen(json));
        if (fStale) {
            fStale = false;
            Request();
        }
        return;
    }

    // Nodes keep their objects (and so their IDs for the screen reader)
    // from one tree to the next; those gone are deleted.
    std::set<uint64> present;
    bool first = !fRootIdentifier;
    fTruncated = tree->getBoolean("truncated"_s).value_or(false);
    std::vector<PendingEvent> events;
    // Only a change of the tree's shape is said as one.
    bool structureChanged = first;
    for (unsigned i = 0; i < nodes->length(); ++i) {
        auto node = nodes->get(i)->asObject();
        if (!node)
            continue;
        uint64 identifier = identifierOf(*node, "id");
        if (!identifier)
            continue;
        if (!identifierOf(*node, "parent")) {
            structureChanged |= fRootIdentifier != identifier;
            fRootIdentifier = identifier;
            structureChanged |= fRoot.Update(*node);
            if (auto title = tree->getString("title"_s); !title.isEmpty() && fRoot.fName.IsEmpty())
                fRoot.fName = makeUTF8CString(title).legacyCStringPointer();
            continue;
        }
        auto& entry = fNodes[identifier];
        if (!entry) {
            entry = std::make_unique<MirrorNode>(*this, identifier);
            entry->Update(*node);
            structureChanged = true;
        } else {
            auto before = entry->Snapshot();
            structureChanged |= entry->Update(*node);
            if (!first)
                Compare(*entry, before, events);
        }
        present.insert(identifier);
    }
    for (auto it = fNodes.begin(); it != fNodes.end();) {
        if (present.count(it->first))
            ++it;
        else {
            it = fNodes.erase(it);
            structureChanged = true;
        }
    }
    // A cut-off tree names children it does not hold.
    auto keepPresent = [&](std::vector<uint64>& children) {
        children.erase(std::remove_if(children.begin(), children.end(), [&](uint64 child) {
            return !present.count(child);
        }), children.end());
    };
    keepPresent(fRoot.fChildren);
    for (auto& [identifier, node] : fNodes)
        keepPresent(node->fChildren);

    if (getenv("SUMMIT_AX_TRACE"))
        fprintf(stderr, "Summit accessibility: mirror has %zu nodes, %zu events, focus %llu, %.1f ms\n", fNodes.size() + 1, events.size(), (unsigned long long)(fPendingFocus ? fPendingFocus : identifierOf(*tree, "focus")), (system_time() - start) / 1000.0);
    if (structureChanged)
        fRoot.NotifyEvent(first ? B_ACCESSIBLE_EVENT_DOCUMENT_LOADED : B_ACCESSIBLE_EVENT_CHILDREN_CHANGED);
    for (auto& event : events) {
        if (MirrorNode* node = Node(event.node))
            node->NotifyEvent(event.event, event.details.IsEmpty() ? nullptr : &event.details);
    }
    uint64 focus = fPendingFocus ? fPendingFocus : identifierOf(*tree, "focus");
    fPendingFocus = 0;
    if (focus && focus != fFocus) {
        if (MirrorNode* node = Node(focus))
            Focused(*node);
    }
    if (fStale) {
        fStale = false;
        Request();
    }
}

// The events air/OS's own views send for the same changes: the screen reader
// speaks those about the focused control (and a selected item of it).
void Mirror::Compare(MirrorNode& node, const NodeSnapshot& before, std::vector<PendingEvent>& events)
{
    uint64 changedStates = node.fStates ^ before.states;
    // The focus, unless it is just leaving (the next focus is said instead).
    bool focused = node.fIdentifier == fFocus
        && !((changedStates & B_ACCESSIBLE_STATE_FOCUSED) && !(node.fStates & B_ACCESSIBLE_STATE_FOCUSED));
    if (!focused) {
        // Only an item of the focused list matters besides the focus.
        if (fFocus && node.fParent == fFocus && (changedStates & B_ACCESSIBLE_STATE_SELECTED) && (node.fStates & B_ACCESSIBLE_STATE_SELECTED)) {
            PendingEvent event { node.fIdentifier, B_ACCESSIBLE_EVENT_SELECTION_CHANGED, BMessage() };
            if (MirrorNode* parent = Node(node.fParent)) {
                BMessage container;
                container.AddInt64(B_ACCESSIBLE_FIELD_ID, parent->ID());
                event.details.AddMessage("container", &container);
            }
            events.push_back(std::move(event));
        }
        return;
    }
    if (node.fName != before.name || (changedStates & B_ACCESSIBLE_STATE_EXPANDED)) {
        // The screen reader says the control again: its name, or whether it
        // is expanded now.
        events.push_back({ node.fIdentifier, B_ACCESSIBLE_EVENT_NAME_CHANGED, BMessage() });
    }
    bool rangeChanged = node.fHasRange != before.hasRange
        || (node.fHasRange && node.fRange[0] != before.range[0]);
    // Text events while the field keeps the focus (its caret and a
    // password's length are only known then).
    bool typing = focused && (node.fStates & before.states & B_ACCESSIBLE_STATE_FOCUSED);
    if (typing && (node.fStates & B_ACCESSIBLE_STATE_EDITABLE))
        CompareText(node, before, events);
    else if (node.fValue != before.value || rangeChanged
        || (changedStates & (B_ACCESSIBLE_STATE_CHECKED | B_ACCESSIBLE_STATE_MIXED | B_ACCESSIBLE_STATE_PRESSED)))
        events.push_back({ node.fIdentifier, B_ACCESSIBLE_EVENT_VALUE_CHANGED, BMessage() });
    if (changedStates & B_ACCESSIBLE_STATE_DISABLED)
        events.push_back({ node.fIdentifier, B_ACCESSIBLE_EVENT_STATE_CHANGED, BMessage() });
}

// Typing and the caret in the focused text field, as a BTextView says them.
void Mirror::CompareText(MirrorNode& node, const NodeSnapshot& before, std::vector<PendingEvent>& events)
{
    bool hidden = node.fStates & B_ACCESSIBLE_STATE_PROTECTED;
    bool textChanged = false;
    if (hidden) {
        // Only the length is known: what was typed is what it grew by,
        // besides a selection it replaced (unless that was as long).
        int32 selected = before.selection[0] >= 0 ? std::abs(before.selection[1] - before.selection[0]) : 0;
        int32 inserted = node.fLength - (before.length - selected);
        int32 deleted = inserted > 0 ? 0 : before.length - node.fLength;
        if (node.fLength != before.length) {
            BMessage details;
            details.AddInt32("offset", std::max<int32>(0, std::min(before.selection[0], before.selection[1])));
            details.AddInt32("length", inserted > 0 ? inserted : deleted);
            details.AddBool("hidden", true);
            events.push_back({ node.fIdentifier, inserted > 0 ? B_ACCESSIBLE_EVENT_TEXT_INSERTED : B_ACCESSIBLE_EVENT_TEXT_DELETED, std::move(details) });
            textChanged = true;
        }
    } else if (node.fValue != before.value) {
        const char* oldText = before.value.String();
        const char* newText = node.fValue.String();
        int32 oldLength = before.value.Length();
        int32 newLength = node.fValue.Length();
        // Typed or deleted at the caret: "aa" -> "aba" is "b" inserted
        // where the caret is now, which the common start and end can not
        // tell from "ab" + "a".
        int32 caret = node.fSelection[0] == node.fSelection[1] ? node.fSelection[1] : -1;
        int32 delta = newLength - oldLength;
        if (caret >= 0 && delta > 0 && caret - delta >= 0 && caret <= newLength
            && !memcmp(oldText, newText, caret - delta) && !memcmp(oldText + caret - delta, newText + caret, oldLength - (caret - delta))) {
            BMessage details;
            details.AddInt32("offset", caret - delta);
            details.AddInt32("length", delta);
            details.AddString("text", utf8Part(node.fValue, caret - delta, caret));
            events.push_back({ node.fIdentifier, B_ACCESSIBLE_EVENT_TEXT_INSERTED, std::move(details) });
        } else if (caret >= 0 && delta < 0 && caret - delta <= oldLength
            && !memcmp(oldText, newText, caret) && !memcmp(oldText + caret - delta, newText + caret, newLength - caret)) {
            BMessage details;
            details.AddInt32("offset", caret);
            details.AddInt32("length", -delta);
            details.AddString("text", utf8Part(before.value, caret, caret - delta));
            events.push_back({ node.fIdentifier, B_ACCESSIBLE_EVENT_TEXT_DELETED, std::move(details) });
        } else {
            // Otherwise what changed between the parts both texts begin
            // and end with.
            int32 prefix = 0;
            while (prefix < oldLength && prefix < newLength && oldText[prefix] == newText[prefix])
                prefix++;
            while (prefix > 0 && ((prefix < oldLength && isContinuationByte(oldText[prefix])) || (prefix < newLength && isContinuationByte(newText[prefix]))))
                prefix--;
            int32 suffix = 0;
            while (suffix < oldLength - prefix && suffix < newLength - prefix && oldText[oldLength - 1 - suffix] == newText[newLength - 1 - suffix])
                suffix++;
            while (suffix > 0 && isContinuationByte(oldText[oldLength - suffix]))
                suffix--;
            auto add = [&](accessible_event event, const BString& text, int32 start, int32 end) {
                if (end <= start)
                    return;
                BMessage details;
                details.AddInt32("offset", start);
                details.AddInt32("length", end - start);
                details.AddString("text", utf8Part(text, start, end));
                events.push_back({ node.fIdentifier, event, std::move(details) });
            };
            add(B_ACCESSIBLE_EVENT_TEXT_DELETED, before.value, prefix, oldLength - suffix);
            add(B_ACCESSIBLE_EVENT_TEXT_INSERTED, node.fValue, prefix, newLength - suffix);
        }
        textChanged = true;
    }

    if (node.fSelection[0] < 0 || (!textChanged && node.fSelection[0] == before.selection[0] && node.fSelection[1] == before.selection[1]))
        return;
    events.push_back({ node.fIdentifier, B_ACCESSIBLE_EVENT_CARET_MOVED, CaretDetails(node) });
}

// Where the caret is, with the character after it and its line (or the
// selected text), as a BTextView says it.
BMessage Mirror::CaretDetails(const MirrorNode& node)
{
    bool hidden = node.fStates & B_ACCESSIBLE_STATE_PROTECTED;
    int32 start = node.fSelection[0];
    int32 end = node.fSelection[1];
    BMessage details;
    details.AddInt32("caret", end);
    details.AddInt32(B_ACCESSIBLE_FIELD_SEL_START, start);
    details.AddInt32(B_ACCESSIBLE_FIELD_SEL_END, end);
    if (!hidden) {
        const BString& text = node.fValue;
        if (start != end)
            details.AddString("text", utf8Part(text, std::min(start, end), std::max(start, end)));
        else {
            // The character after the caret and the caret's line.
            int32 length = 0;
            if (end < text.Length()) {
                length = 1;
                while (end + length < text.Length() && isContinuationByte(text.String()[end + length]))
                    length++;
            }
            details.AddString("char", utf8Part(text, end, end + length));
            int32 line = 0;
            int32 lineStart = 0;
            for (int32 i = 0; i < end && i < text.Length(); i++) {
                if (text.String()[i] == '\n') {
                    line++;
                    lineStart = i + 1;
                }
            }
            int32 lineEnd = text.FindFirst('\n', end);
            if (lineEnd < 0)
                lineEnd = text.Length();
            details.AddInt32("line", line);
            details.AddString("line_text", utf8Part(text, lineStart, lineEnd));
        }
    }
    return details;
}

// The focus moved to a node: a text field also says where its caret is, so
// that the screen reader knows the line it starts on.
void Mirror::Focused(MirrorNode& node)
{
    fFocus = node.fIdentifier;
    node.NotifyEvent(B_ACCESSIBLE_EVENT_FOCUS_CHANGED);
    if ((node.fStates & B_ACCESSIBLE_STATE_EDITABLE) && node.fSelection[0] >= 0) {
        BMessage details = CaretDetails(node);
        node.NotifyEvent(B_ACCESSIBLE_EVENT_CARET_MOVED, &details);
    }
}

void Mirror::changed(const BMessage& message)
{
    if (!BAccessible::IsEnabled()) {
        // The screen reader quit: the page stops sending.
        if (fRequested) {
            fRequested = false;
            fInFlight = false;
            fStale = false;
            Send(true);
            Clear();
        }
        return;
    }
    if (message.GetBool("reset", false)) {
        if (!fRequested)
            return;
        Clear();
        fPendingFocus = 0;
        fFirstCurrentGeneration = fGeneration + 1;
        Request();
        return;
    }
    // What the page's live regions say, when the page is the one in front.
    const char* announcement = nullptr;
    if (message.FindString("announce", &announcement) == B_OK && fRequested) {
        bool front = fView.Window() && fView.Window()->IsActive() && !fView.IsHidden();
        if (getenv("SUMMIT_AX_TRACE"))
            fprintf(stderr, "Summit accessibility: live region says \"%s\"%s%s\n", announcement, message.GetBool("interrupt", false) ? " (interrupting)" : "", front ? "" : " - not said, the page is not in front");
        if (front)
            BAccessible::Announce(announcement, message.GetBool("interrupt", false));
    }
    if (!fRequested)
        return;
    bool wantTree = message.GetBool("tree", false);
    const char* nodes = nullptr;
    if (message.FindString("nodes", &nodes) == B_OK && !NodesChanged(nodes))
        wantTree = true;
    if (uint64 focus = message.GetUInt64("focus", 0); focus && focus != fFocus) {
        if (MirrorNode* node = fRootIdentifier ? Node(focus) : nullptr)
            Focused(*node);
        else {
            // A node the copy does not have yet.
            fPendingFocus = focus;
            wantTree = true;
        }
    }
    if (wantTree)
        Request();
}

// Nodes that changed by themselves; false when the copy lacks one of them
// (so the tree changed too).
bool Mirror::NodesChanged(const char* json)
{
    if (!fRootIdentifier)
        return false;
    auto parsed = JSON::Value::parseJSON(String::fromUTF8(json));
    auto changes = parsed ? parsed->asObject() : nullptr;
    auto nodes = changes ? changes->getArray("nodes"_s) : nullptr;
    if (!nodes)
        return true;
    bool complete = true;
    std::vector<PendingEvent> events;
    for (unsigned i = 0; i < nodes->length(); ++i) {
        auto object = nodes->get(i)->asObject();
        MirrorNode* node = object ? Node(identifierOf(*object, "id")) : nullptr;
        if (!node) {
            // Not news where the page's tree is cut off.
            if (!fTruncated)
                complete = false;
            continue;
        }
        auto before = node->Snapshot();
        node->UpdateFields(*object);
        if (!IsRoot(*node))
            Compare(*node, before, events);
    }
    for (auto& event : events) {
        if (MirrorNode* node = Node(event.node))
            node->NotifyEvent(event.event, event.details.IsEmpty() ? nullptr : &event.details);
    }
    return complete;
}

} // namespace

std::shared_ptr<AccessibilityMirrorHaiku> AccessibilityMirrorHaiku::create(BView& view, std::shared_ptr<WebViewStateHaiku> state)
{
    return std::make_shared<Mirror>(view, std::move(state));
}

#else

std::shared_ptr<AccessibilityMirrorHaiku> AccessibilityMirrorHaiku::create(BView&, std::shared_ptr<WebViewStateHaiku>)
{
    return nullptr;
}

#endif

} // namespace WebKit
