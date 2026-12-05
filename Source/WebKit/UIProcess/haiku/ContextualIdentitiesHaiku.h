/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#include "SummitHaikuTypes.h"
#include <expected>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <wtf/Function.h>
#include <wtf/HashMap.h>
#include <wtf/JSONValues.h>
#include <wtf/RefPtr.h>
#include <wtf/Vector.h>
#include <wtf/text/WTFString.h>

namespace WebKit {

class WebsiteDataStore;

// Firefox's containers (contextual identities) of one persistent profile:
// each has a name, colour and icon, and cookies and site storage of its own
// in a persistent website data store under <profile>/Containers/<id>/. Tabs
// of a container are pages of that store (WebViewContextHaiku::
// createContainer); extensions name it "firefox-container-<id>". The list is
// kept in <profile>/Containers/containers.json. A new profile starts with
// Firefox's four (Personal, Work, Banking, Shopping).
//
// WebKit objects and the list are used on the application (WebKit main)
// thread; the snapshot and the listener may be used from any thread.
class ContextualIdentitiesHaiku final {
public:
    struct Identity {
        uint32_t identifier { 0 };
        String name;
        String color;
        String icon;
    };
    enum class Change : uint8_t { Created, Updated, Removed };
    using Observer = Function<void(Change, const Identity&)>;
    using StoreFactory = Function<RefPtr<WebsiteDataStore>(const String& directory, uint32_t identifier)>;

    static std::shared_ptr<ContextualIdentitiesHaiku> create(const String& profileDirectory, StoreFactory&&);
    ~ContextualIdentitiesHaiku();

    const Vector<Identity>& identities() const { return m_identities; }
    const Identity* identity(uint32_t) const;
    // Null members of update leave those unchanged.
    std::expected<Identity, String> createIdentity(const String& name, const String& color, const String& icon);
    std::expected<Identity, String> updateIdentity(uint32_t, const String& name, const String& color, const String& icon);
    // Removes the container and erases its website data; its directory goes
    // at the next start, when no page can still be using it.
    std::expected<Identity, String> removeIdentity(uint32_t);
    // Firefox's move(): the containers keep their relative order and go to
    // position (-1: the end).
    std::expected<void, String> moveIdentities(const Vector<uint32_t>&, int64_t position);
    // The container's store, made on first use. Null for an unknown container
    // or when its directories cannot be made.
    RefPtr<WebsiteDataStore> dataStore(uint32_t);
    WebsiteDataStore* existingDataStore(uint32_t) const;
    void addObserver(Observer&&);

    // Any thread.
    struct Snapshot {
        uint32 identifier;
        std::string name;
        std::string color;
        std::string icon;
        uint32 rgb;
    };
    std::vector<Snapshot> snapshot() const;
    // B_WEBKIT_CONTAINERS_CHANGED (WebKitContext.h) goes here after each change.
    void setListener(const BMessenger&);

    static const Vector<std::pair<ASCIILiteral, ASCIILiteral>>& colors();
    static const Vector<ASCIILiteral>& icons();
    static String colorCode(const String& color);
    static uint32 colorRGB(const String& color);

private:
    ContextualIdentitiesHaiku(const String& directory, StoreFactory&&);
    void load();
    bool save() const;
    void changed(Change, const Identity&);
    void updateSnapshot();

    const String m_directory;
    StoreFactory m_storeFactory;
    Vector<Identity> m_identities;
    Vector<uint32_t> m_removed;
    uint32_t m_nextIdentifier { 1 };
    HashMap<uint32_t, RefPtr<WebsiteDataStore>> m_stores;
    Vector<Observer> m_observers;

    mutable std::mutex m_lock;
    std::vector<Snapshot> m_snapshot;
    BMessenger m_listener;
};

// Firefox's ContextualIdentity object: name, icon, iconUrl, color, colorCode
// and cookieStoreId ("firefox-container-<id>").
Ref<JSON::Object> contextualIdentityJSONHaiku(const ContextualIdentitiesHaiku::Identity&);

} // namespace WebKit
