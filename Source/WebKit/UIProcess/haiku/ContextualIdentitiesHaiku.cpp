/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "ContextualIdentitiesHaiku.h"

#include "StoragePathsHaiku.h"
#include "WebKitContext.h"
#include "WebsiteDataStore.h"
#include "WebsiteDataType.h"
#include "SummitHaikuTypes.h"
#include <algorithm>
#include <wtf/FileSystem.h>
#include <wtf/JSONValues.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/text/MakeString.h>

namespace WebKit {

static constexpr auto listFileName = "containers.json"_s;
static constexpr size_t maximumNameLength = 256;
static constexpr size_t maximumIdentities = 1000;

// Firefox's palette and icons (toolkit/components/contextualidentity).
const Vector<std::pair<ASCIILiteral, ASCIILiteral>>& ContextualIdentitiesHaiku::colors()
{
    static NeverDestroyed<Vector<std::pair<ASCIILiteral, ASCIILiteral>>> colors(std::initializer_list<std::pair<ASCIILiteral, ASCIILiteral>> {
        { "blue"_s, "#37adff"_s }, { "turquoise"_s, "#00c79a"_s }, { "green"_s, "#51cd00"_s }, { "yellow"_s, "#ffcb00"_s },
        { "orange"_s, "#ff9f00"_s }, { "red"_s, "#ff613d"_s }, { "pink"_s, "#ff4bda"_s }, { "purple"_s, "#af51f5"_s },
        { "toolbar"_s, "#7c7c7d"_s } });
    return colors.get();
}

const Vector<ASCIILiteral>& ContextualIdentitiesHaiku::icons()
{
    static NeverDestroyed<Vector<ASCIILiteral>> icons(std::initializer_list<ASCIILiteral> {
        "fingerprint"_s, "briefcase"_s, "dollar"_s, "cart"_s, "circle"_s, "gift"_s, "vacation"_s, "food"_s, "fruit"_s,
        "pet"_s, "tree"_s, "chill"_s, "fence"_s });
    return icons.get();
}

String ContextualIdentitiesHaiku::colorCode(const String& color)
{
    for (auto& [name, code] : colors()) {
        if (color == name)
            return code;
    }
    return { };
}

uint32 ContextualIdentitiesHaiku::colorRGB(const String& color)
{
    auto code = colorCode(color);
    if (code.length() != 7)
        return 0;
    uint32 value = 0;
    for (unsigned i = 1; i < 7; ++i)
        value = value << 4 | toASCIIHexValue(code[i]);
    return value;
}

static bool knownColor(const String& color)
{
    return !ContextualIdentitiesHaiku::colorCode(color).isNull();
}

static bool knownIcon(const String& icon)
{
    auto& icons = ContextualIdentitiesHaiku::icons();
    return std::ranges::find_if(icons, [&](auto& name) { return icon == name; }) != icons.end();
}

Ref<JSON::Object> contextualIdentityJSONHaiku(const ContextualIdentitiesHaiku::Identity& identity)
{
    Ref object = JSON::Object::create();
    object->setString("name"_s, identity.name);
    object->setString("icon"_s, identity.icon);
    // Firefox's own address of the icon; Summit has none to offer, so pages
    // (Multi-Account Containers) draw their own (getSupportedIcons()).
    object->setString("iconUrl"_s, makeString("resource://usercontext-content/"_s, identity.icon, ".svg"_s));
    object->setString("color"_s, identity.color);
    object->setString("colorCode"_s, ContextualIdentitiesHaiku::colorCode(identity.color));
    object->setString("cookieStoreId"_s, makeString("firefox-container-"_s, identity.identifier));
    return object;
}

std::shared_ptr<ContextualIdentitiesHaiku> ContextualIdentitiesHaiku::create(const String& profileDirectory, StoreFactory&& factory)
{
    ASSERT(RunLoop::isMain());
    auto directory = storageDirectoryPathHaiku(false, profileDirectory, "Containers"_s, true);
    if (directory.isEmpty())
        return nullptr;
    std::shared_ptr<ContextualIdentitiesHaiku> result(new ContextualIdentitiesHaiku(directory, WTF::move(factory)), [](ContextualIdentitiesHaiku* identities) {
        if (RunLoop::isMain())
            delete identities;
        else
            RunLoop::mainSingleton().dispatch([identities] { delete identities; });
    });
    result->load();
    return result;
}

ContextualIdentitiesHaiku::ContextualIdentitiesHaiku(const String& directory, StoreFactory&& factory)
    : m_directory(directory)
    , m_storeFactory(WTF::move(factory))
{
}

ContextualIdentitiesHaiku::~ContextualIdentitiesHaiku() = default;

void ContextualIdentitiesHaiku::load()
{
    auto path = FileSystem::pathByAppendingComponent(m_directory, listFileName);
    auto data = FileSystem::readEntireFile(path);
    RefPtr value = data ? JSON::Value::parseJSON(String::fromUTF8(data->span())) : nullptr;
    RefPtr object = value ? value->asObject() : nullptr;
    if (!object) {
        // A new profile (or an unreadable list, which is kept aside): Firefox's
        // four containers.
        if (data)
            FileSystem::moveFile(path, makeString(path, ".bad"_s));
        m_identities = {
            { 1, "Personal"_s, "blue"_s, "fingerprint"_s },
            { 2, "Work"_s, "orange"_s, "briefcase"_s },
            { 3, "Banking"_s, "green"_s, "dollar"_s },
            { 4, "Shopping"_s, "pink"_s, "cart"_s },
        };
        m_nextIdentifier = 5;
        save();
        updateSnapshot();
        return;
    }
    m_nextIdentifier = std::max<uint32_t>(1, object->getInteger("next"_s).value_or(1));
    if (RefPtr list = object->getArray("identities"_s)) {
        for (auto& entry : *list) {
            RefPtr identity = entry->asObject();
            if (!identity)
                continue;
            auto identifier = identity->getInteger("id"_s).value_or(0);
            auto name = identity->getString("name"_s);
            auto color = identity->getString("color"_s);
            auto icon = identity->getString("icon"_s);
            if (identifier <= 0 || static_cast<uint64_t>(identifier) > std::numeric_limits<uint32_t>::max() - 1 || name.isNull()
                || this->identity(identifier) || m_identities.size() >= maximumIdentities)
                continue;
            m_identities.append({ static_cast<uint32_t>(identifier), name, knownColor(color) ? color : "blue"_s, knownIcon(icon) ? icon : "circle"_s });
            m_nextIdentifier = std::max<uint32_t>(m_nextIdentifier, identifier + 1);
        }
    }
    // The data of containers removed while their pages were open.
    bool removedAny = false;
    if (RefPtr removed = object->getArray("removed"_s)) {
        for (auto& entry : *removed) {
            auto identifier = entry->asInteger().value_or(0);
            if (identifier <= 0 || this->identity(identifier))
                continue;
            FileSystem::deleteNonEmptyDirectory(FileSystem::pathByAppendingComponent(m_directory, String::number(identifier)));
            removedAny = true;
        }
    }
    if (removedAny)
        save();
    updateSnapshot();
}

bool ContextualIdentitiesHaiku::save() const
{
    Ref list = JSON::Array::create();
    for (auto& identity : m_identities) {
        Ref object = JSON::Object::create();
        object->setInteger("id"_s, identity.identifier);
        object->setString("name"_s, identity.name);
        object->setString("color"_s, identity.color);
        object->setString("icon"_s, identity.icon);
        list->pushObject(WTF::move(object));
    }
    Ref removed = JSON::Array::create();
    for (auto identifier : m_removed)
        removed->pushInteger(identifier);
    Ref root = JSON::Object::create();
    root->setInteger("version"_s, 1);
    root->setInteger("next"_s, m_nextIdentifier);
    root->setArray("identities"_s, WTF::move(list));
    root->setArray("removed"_s, WTF::move(removed));
    auto text = makeUTF8CString(root->toJSONString());
    auto path = FileSystem::pathByAppendingComponent(m_directory, listFileName);
    auto temporary = makeString(path, ".new"_s);
    // Written aside and renamed, so a crash never leaves half a list.
    if (FileSystem::overwriteEntireFile(temporary, byteCast<uint8_t>(text.span())) != text.length()) {
        FileSystem::deleteFile(temporary);
        return false;
    }
    return FileSystem::moveFile(temporary, path);
}

const ContextualIdentitiesHaiku::Identity* ContextualIdentitiesHaiku::identity(uint32_t identifier) const
{
    auto found = std::ranges::find_if(m_identities, [&](auto& identity) { return identity.identifier == identifier; });
    return found == m_identities.end() ? nullptr : &*found;
}

static std::optional<String> invalidMembers(const String& name, const String& color, const String& icon)
{
    if (!name.isNull() && (name.length() > maximumNameLength || name.contains('\0')))
        return "the name is too long"_s;
    if (!color.isNull() && !knownColor(color))
        return makeString("Invalid color name: "_s, color);
    if (!icon.isNull() && !knownIcon(icon))
        return makeString("Invalid icon name: "_s, icon);
    return std::nullopt;
}

std::expected<ContextualIdentitiesHaiku::Identity, String> ContextualIdentitiesHaiku::createIdentity(const String& name, const String& color, const String& icon)
{
    ASSERT(RunLoop::isMain());
    if (name.isNull() || color.isNull() || icon.isNull())
        return std::unexpected("name, color and icon are required"_s);
    if (auto error = invalidMembers(name, color, icon))
        return std::unexpected(*error);
    if (m_identities.size() >= maximumIdentities || m_nextIdentifier == std::numeric_limits<uint32_t>::max())
        return std::unexpected("there are too many containers"_s);
    Identity identity { m_nextIdentifier++, name, color, icon };
    m_identities.append(identity);
    save();
    changed(Change::Created, identity);
    return identity;
}

std::expected<ContextualIdentitiesHaiku::Identity, String> ContextualIdentitiesHaiku::updateIdentity(uint32_t identifier, const String& name, const String& color, const String& icon)
{
    ASSERT(RunLoop::isMain());
    auto* identity = const_cast<Identity*>(this->identity(identifier));
    if (!identity)
        return std::unexpected(makeString("Invalid contextual identity: firefox-container-"_s, identifier));
    if (auto error = invalidMembers(name, color, icon))
        return std::unexpected(*error);
    if (!name.isNull())
        identity->name = name;
    if (!color.isNull())
        identity->color = color;
    if (!icon.isNull())
        identity->icon = icon;
    auto result = *identity;
    save();
    changed(Change::Updated, result);
    return result;
}

static OptionSet<WebsiteDataType> containerDataTypes()
{
    return { WebsiteDataType::Cookies, WebsiteDataType::DiskCache, WebsiteDataType::MemoryCache, WebsiteDataType::LocalStorage,
        WebsiteDataType::SessionStorage, WebsiteDataType::IndexedDBDatabases, WebsiteDataType::ServiceWorkerRegistrations,
        WebsiteDataType::DOMCache, WebsiteDataType::HSTSCache, WebsiteDataType::FileSystem };
}

std::expected<ContextualIdentitiesHaiku::Identity, String> ContextualIdentitiesHaiku::removeIdentity(uint32_t identifier)
{
    ASSERT(RunLoop::isMain());
    auto index = m_identities.findIf([&](auto& identity) { return identity.identifier == identifier; });
    if (index == notFound)
        return std::unexpected(makeString("Invalid contextual identity: firefox-container-"_s, identifier));
    auto removed = m_identities[index];
    m_identities.removeAt(index);
    m_removed.append(identifier);
    save();
    // The host closes the container's tabs when it hears of the removal;
    // their data goes now, and the directory at the next start.
    if (auto store = m_stores.take(identifier))
        store->removeData(containerDataTypes(), -WallTime::infinity(), [store] { });
    else
        FileSystem::deleteNonEmptyDirectory(FileSystem::pathByAppendingComponent(m_directory, String::number(identifier)));
    changed(Change::Removed, removed);
    return removed;
}

std::expected<void, String> ContextualIdentitiesHaiku::moveIdentities(const Vector<uint32_t>& identifiers, int64_t position)
{
    ASSERT(RunLoop::isMain());
    Vector<Identity> moved;
    for (auto identifier : identifiers) {
        auto* identity = this->identity(identifier);
        if (!identity)
            return std::unexpected(makeString("Invalid contextual identity: firefox-container-"_s, identifier));
        if (moved.containsIf([&](auto& entry) { return entry.identifier == identifier; }))
            return std::unexpected("a container is named twice"_s);
        moved.append(*identity);
    }
    Vector<Identity> rest;
    for (auto& identity : m_identities) {
        if (!identifiers.contains(identity.identifier))
            rest.append(identity);
    }
    if (position < -1 || position > static_cast<int64_t>(rest.size()))
        return std::unexpected("Invalid position"_s);
    size_t at = position == -1 ? rest.size() : static_cast<size_t>(position);
    rest.insertVector(at, moved);
    m_identities = WTF::move(rest);
    save();
    // Firefox reports a move as onUpdated of each moved container.
    for (auto& identity : moved)
        changed(Change::Updated, identity);
    return { };
}

RefPtr<WebsiteDataStore> ContextualIdentitiesHaiku::dataStore(uint32_t identifier)
{
    ASSERT(RunLoop::isMain());
    if (!identity(identifier))
        return nullptr;
    if (auto store = m_stores.get(identifier))
        return store;
    auto directory = storageDirectoryPathHaiku(false, m_directory, String::number(identifier), true);
    if (directory.isEmpty())
        return nullptr;
    RefPtr store = m_storeFactory(directory, identifier);
    if (store)
        m_stores.set(identifier, store);
    return store;
}

WebsiteDataStore* ContextualIdentitiesHaiku::existingDataStore(uint32_t identifier) const
{
    return m_stores.get(identifier);
}

void ContextualIdentitiesHaiku::addObserver(Observer&& observer)
{
    ASSERT(RunLoop::isMain());
    m_observers.append(WTF::move(observer));
}

void ContextualIdentitiesHaiku::updateSnapshot()
{
    std::vector<Snapshot> snapshot;
    snapshot.reserve(m_identities.size());
    for (auto& identity : m_identities) {
        snapshot.push_back({ identity.identifier, makeUTF8CString(identity.name).toStdString(), makeUTF8CString(identity.color).toStdString(),
            makeUTF8CString(identity.icon).toStdString(), colorRGB(identity.color) });
    }
    std::lock_guard guard(m_lock);
    m_snapshot = WTF::move(snapshot);
}

void ContextualIdentitiesHaiku::changed(Change change, const Identity& identity)
{
    updateSnapshot();
    BMessenger listener;
    {
        std::lock_guard guard(m_lock);
        listener = m_listener;
    }
    if (listener.IsValid()) {
        BMessage message(B_WEBKIT_CONTAINERS_CHANGED);
        message.AddString("event", change == Change::Created ? "created" : change == Change::Updated ? "updated" : "removed");
        message.AddUInt32("container", identity.identifier);
        listener.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
    }
    for (auto& observer : m_observers)
        observer(change, identity);
}

std::vector<ContextualIdentitiesHaiku::Snapshot> ContextualIdentitiesHaiku::snapshot() const
{
    std::lock_guard guard(m_lock);
    return m_snapshot;
}

void ContextualIdentitiesHaiku::setListener(const BMessenger& listener)
{
    std::lock_guard guard(m_lock);
    m_listener = listener;
}

} // namespace WebKit
