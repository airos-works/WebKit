/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "SitePermissionsHaiku.h"

#include "APIArray.h"
#include "APIGeolocationProvider.h"
#include "APINotificationProvider.h"
#include "APINumber.h"
#include "APISecurityOrigin.h"
#include "NetworkProcessProxy.h"
#include "WebGeolocationManagerProxy.h"
#include "WebGeolocationPosition.h"
#include "WebKitContext.h"
#include "WebNotification.h"
#include "WebNotificationManagerProxy.h"
#include "WebPageProxy.h"
#include "WebProcessPool.h"
#include "WebViewPrivate.h"
#include "WebsiteDataStore.h"
#include <Message.h>
#include <WebCore/GeolocationPositionData.h>
#include <WebCore/NotificationDirection.h>
#include <WebCore/SecurityOrigin.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/text/MakeString.h>

namespace WebKit {

namespace {

class NotificationProviderHaiku final : public API::NotificationProvider {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(NotificationProviderHaiku);
public:
    explicit NotificationProviderHaiku(std::weak_ptr<SitePermissionsHaiku> permissions)
        : m_permissions(std::move(permissions)) { }

    bool show(WebPageProxy* page, WebNotification& notification, RefPtr<WebCore::NotificationResources>&&) override
    {
        auto permissions = m_permissions.lock();
        return permissions && permissions->showNotification(page, notification);
    }
    void cancel(WebNotification& notification) override
    {
        if (auto permissions = m_permissions.lock())
            permissions->cancelNotification(notification);
    }
    void didDestroyNotification(WebNotification& notification) override
    {
        if (auto permissions = m_permissions.lock())
            permissions->forgetNotification(notification);
    }
    HashMap<String, bool> notificationPermissions() override
    {
        auto permissions = m_permissions.lock();
        return permissions ? permissions->decisions(SitePermissionsHaiku::Kind::Notifications) : HashMap<String, bool> { };
    }

private:
    const std::weak_ptr<SitePermissionsHaiku> m_permissions;
};

// The contexts' permissions, private ones marked, for the notifications of
// service workers.
Vector<std::pair<std::weak_ptr<SitePermissionsHaiku>, bool>>& sitePermissionsRegistry()
{
    static NeverDestroyed<Vector<std::pair<std::weak_ptr<SitePermissionsHaiku>, bool>>> registry;
    return registry;
}

// Service workers' notifications (registration.showNotification(), which a
// push event's handler calls, Summit #148) go to WebKit's one manager for
// every store, not to a process pool's. They are shown by the context of
// their store's kind: a private window's context for an ephemeral store.
class PersistentNotificationProviderHaiku final : public API::NotificationProvider {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(PersistentNotificationProviderHaiku);
public:
    bool show(WebPageProxy*, WebNotification& notification, RefPtr<WebCore::NotificationResources>&&) override
    {
        auto permissions = find(notification.sessionID().isEphemeral());
        return permissions && permissions->showNotification(nullptr, notification);
    }
    void cancel(WebNotification& notification) override
    {
        forEach([&](SitePermissionsHaiku& permissions) {
            permissions.cancelNotification(notification);
        });
    }
    void didDestroyNotification(WebNotification& notification) override
    {
        forEach([&](SitePermissionsHaiku& permissions) {
            permissions.forgetNotification(notification);
        });
    }
    HashMap<String, bool> notificationPermissions() override
    {
        auto permissions = find(false);
        return permissions ? permissions->decisions(SitePermissionsHaiku::Kind::Notifications) : HashMap<String, bool> { };
    }

private:
    static std::shared_ptr<SitePermissionsHaiku> find(bool privateBrowsing)
    {
        auto& registry = sitePermissionsRegistry();
        registry.removeAllMatching([](auto& entry) {
            return entry.first.expired();
        });
        for (auto& [weakPermissions, isPrivate] : registry) {
            if (isPrivate == privateBrowsing) {
                if (auto permissions = weakPermissions.lock())
                    return permissions;
            }
        }
        return nullptr;
    }
    static void forEach(NOESCAPE const Function<void(SitePermissionsHaiku&)>& function)
    {
        for (auto& entry : sitePermissionsRegistry()) {
            if (auto permissions = entry.first.lock())
                function(*permissions);
        }
    }
};

#if ENABLE(GEOLOCATION)
class GeolocationProviderHaiku final : public API::GeolocationProvider {
    WTF_MAKE_TZONE_ALLOCATED_INLINE(GeolocationProviderHaiku);
public:
    explicit GeolocationProviderHaiku(std::weak_ptr<SitePermissionsHaiku> permissions)
        : m_permissions(std::move(permissions)) { }

    void startUpdating(WebGeolocationManagerProxy& manager) override
    {
        if (auto permissions = m_permissions.lock())
            permissions->geolocationStart(manager);
        else
            manager.providerDidFailToDeterminePosition("Location is not available"_s);
    }
    void stopUpdating(WebGeolocationManagerProxy&) override
    {
        if (auto permissions = m_permissions.lock())
            permissions->geolocationStop();
    }
    void setEnableHighAccuracy(WebGeolocationManagerProxy&, bool enabled) override
    {
        if (auto permissions = m_permissions.lock())
            permissions->geolocationAccuracy(enabled);
    }

private:
    const std::weak_ptr<SitePermissionsHaiku> m_permissions;
};
#endif

} // namespace

std::shared_ptr<SitePermissionsHaiku> SitePermissionsHaiku::create(WebProcessPool& processPool, bool privateBrowsing)
{
    std::shared_ptr<SitePermissionsHaiku> permissions(new SitePermissionsHaiku(processPool, privateBrowsing));
    permissions->install();
    return permissions;
}

SitePermissionsHaiku::SitePermissionsHaiku(WebProcessPool& processPool, bool privateBrowsing)
    : m_processPool(processPool)
    , m_private(privateBrowsing)
{
}

SitePermissionsHaiku::~SitePermissionsHaiku() = default;

void SitePermissionsHaiku::install()
{
    ASSERT(RunLoop::isMain());
    if (RefPtr manager = m_processPool.supplement<WebNotificationManagerProxy>())
        manager->setProvider(makeUnique<NotificationProviderHaiku>(weak_from_this()));
    sitePermissionsRegistry().append({ weak_from_this(), m_private });
    static bool persistentProviderInstalled;
    if (!std::exchange(persistentProviderInstalled, true))
        WebNotificationManagerProxy::serviceWorkerManagerSingleton().setProvider(makeUnique<PersistentNotificationProviderHaiku>());
#if ENABLE(GEOLOCATION)
    if (RefPtr manager = m_processPool.supplement<WebGeolocationManagerProxy>())
        manager->setProvider(makeUnique<GeolocationProviderHaiku>(weak_from_this()));
#endif
}

void SitePermissionsHaiku::shutdown()
{
    ASSERT(RunLoop::isMain());
    while (!m_bluetoothViews.isEmpty())
        cancelBluetoothRequests(m_bluetoothViews.begin()->value);
    m_shutdown = true;
    m_listener = BMessenger();
    auto pending = std::exchange(m_pending, { });
    for (auto& request : pending.values()) {
        if (request.completion)
            request.completion(false);
        if (request.mediaCompletion)
            request.mediaCompletion(false, { });
        if (request.screenCompletion)
            request.screenCompletion(false, { }, false);
    }
    if (m_geolocation)
        m_geolocation->providerDidFailToDeterminePosition("Location is not available"_s);
    m_geolocation = nullptr;
}

std::optional<SitePermissionsHaiku::Kind> SitePermissionsHaiku::kindForName(const String& name)
{
    if (name == "notifications"_s)
        return Kind::Notifications;
    if (name == "geolocation"_s)
        return Kind::Geolocation;
    if (name == "camera"_s)
        return Kind::Camera;
    if (name == "microphone"_s)
        return Kind::Microphone;
    if (name == "storage-access"_s)
        return Kind::StorageAccess;
    return std::nullopt;
}

ASCIILiteral SitePermissionsHaiku::nameForKind(Kind kind)
{
    switch (kind) {
    case Kind::Notifications:
        return "notifications"_s;
    case Kind::Geolocation:
        return "geolocation"_s;
    case Kind::Camera:
        return "camera"_s;
    case Kind::Microphone:
        return "microphone"_s;
    case Kind::StorageAccess:
        return "storage-access"_s;
    }
    return "notifications"_s;
}

void SitePermissionsHaiku::setListener(const BMessenger& listener)
{
    ASSERT(RunLoop::isMain());
    m_listener = listener;
    if (!listener.IsValid()) {
        m_bluetoothViews.clear();
        auto pending = std::exchange(m_pending, { });
        for (auto& request : pending.values()) {
            if (request.completion)
                request.completion(false);
            if (request.mediaCompletion)
                request.mediaCompletion(false, { });
            if (request.screenCompletion)
                request.screenCompletion(false, { }, false);
        }
    }
}

bool SitePermissionsHaiku::post(BMessage& message) const
{
    return !m_shutdown && m_listener.IsValid() && m_listener.SendMessage(&message, static_cast<BHandler*>(nullptr), 0) == B_OK;
}

void SitePermissionsHaiku::setDecision(Kind kind, const String& origin, std::optional<bool> allowed)
{
    ASSERT(RunLoop::isMain());
    if (origin.isEmpty())
        return;
    auto& decisions = m_decisions[static_cast<size_t>(kind)];
    if (allowed)
        decisions.set(origin, *allowed);
    else if (!decisions.remove(origin))
        return;
    updateWebProcesses(kind, origin, allowed);
}

std::optional<bool> SitePermissionsHaiku::decision(Kind kind, const String& origin) const
{
    auto& decisions = m_decisions[static_cast<size_t>(kind)];
    auto found = decisions.find(origin);
    if (found == decisions.end())
        return std::nullopt;
    return found->value;
}

HashMap<String, bool> SitePermissionsHaiku::decisions(Kind kind) const
{
    return m_decisions[static_cast<size_t>(kind)];
}

// Web processes cache the notification decisions they were given at launch
// and the answers they received; tell them all about a change.
void SitePermissionsHaiku::updateWebProcesses(Kind kind, const String& origin, std::optional<bool> allowed)
{
    if (kind != Kind::Notifications)
        return;
    RefPtr manager = m_processPool.supplement<WebNotificationManagerProxy>();
    if (!manager)
        return;
    Ref apiOrigin = API::SecurityOrigin::createFromString(origin);
    // A site that may no longer show notifications loses its push
    // subscriptions (WebPushServiceHaiku), in the persistent stores whose
    // network process runs: on Haiku each store has its own, and WebKit's
    // manager for service workers would start one for every container to
    // tell it.
    if (!m_private && !(allowed && *allowed)) {
        auto securityOrigin = apiOrigin->securityOrigin();
        WebsiteDataStore::forEachWebsiteDataStore([&](WebsiteDataStore& store) {
            if (RefPtr networkProcess = store.isPersistent() ? store.networkProcessIfExists() : nullptr)
                networkProcess->removePushSubscriptionsForOrigin(store.sessionID(), securityOrigin, [](unsigned) { });
        });
    }
    if (allowed)
        manager->providerDidUpdateNotificationPolicy(apiOrigin.ptr(), *allowed);
    else {
        Ref origins = API::Array::create({ RefPtr<API::Object> { WTF::move(apiOrigin) } });
        manager->providerDidRemoveNotificationPolicies(origins.ptr());
    }
}

void SitePermissionsHaiku::request(Kind kind, const String& origin, const BMessenger& view, CompletionHandler<void(bool)>&& completion)
{
    ask(kind, origin, view, WTF::move(completion), { });
}

void SitePermissionsHaiku::requestStorageAccess(const String& topSite, const String& embeddedSite, const BMessenger& view, CompletionHandler<void(bool)>&& completion)
{
    if (topSite.isEmpty() || embeddedSite.isEmpty()) {
        completion(false);
        return;
    }
    ask(Kind::StorageAccess, makeString(topSite, ' ', embeddedSite), view, WTF::move(completion), [&](BMessage& message) {
        message.AddString("site", makeUTF8CString(topSite).legacyCStringPointer());
        message.AddString("embedded", makeUTF8CString(embeddedSite).legacyCStringPointer());
    });
}

void SitePermissionsHaiku::ask(Kind kind, const String& origin, const BMessenger& view, CompletionHandler<void(bool)>&& completion, const Function<void(BMessage&)>& describe)
{
    ASSERT(RunLoop::isMain());
    if (auto saved = decision(kind, origin)) {
        completion(*saved);
        return;
    }
    if (m_shutdown || !m_listener.IsValid() || origin.isEmpty() || origin == "null"_s) {
        completion(false);
        return;
    }
    const uint64_t identifier = ++m_lastRequest;
    BMessage message(B_WEBKIT_PERMISSION_REQUESTED);
    message.AddUInt64("identifier", identifier);
    message.AddString("permission", nameForKind(kind).characters());
    message.AddString("origin", makeUTF8CString(origin).legacyCStringPointer());
    message.AddBool("private", m_private);
    if (view.IsValid())
        message.AddMessenger("view", view);
    if (describe)
        describe(message);
    m_pending.add(identifier, Pending { kind, origin, WTF::move(completion) });
    if (!post(message)) {
        if (auto request = m_pending.take(identifier); request.completion)
            request.completion(false);
    }
}

void SitePermissionsHaiku::respond(uint64_t identifier, bool allowed, const String& deviceId, bool shareAudio)
{
    ASSERT(RunLoop::isMain());
    m_bluetoothViews.remove(identifier);
    auto request = m_pending.take(identifier);
    if (request.completion)
        request.completion(allowed);
    if (request.mediaCompletion)
        request.mediaCompletion(allowed, deviceId);
    if (request.screenCompletion)
        request.screenCompletion(allowed, deviceId, allowed && shareAudio);
}

void SitePermissionsHaiku::requestMedia(const String& origin, const BMessenger& view, MediaRequest&& media, ScreenCompletion&& completion)
{
    ASSERT(RunLoop::isMain());
    if (!media.screen) {
        auto camera = media.camera ? decision(Kind::Camera, origin) : std::optional<bool> { true };
        auto microphone = media.microphone ? decision(Kind::Microphone, origin) : std::optional<bool> { true };
        if ((camera && !*camera) || (microphone && !*microphone)) {
            completion(false, { }, false);
            return;
        }
        if (camera && microphone) {
            completion(true, { }, false);
            return;
        }
    }
    if (m_shutdown || !m_listener.IsValid() || origin.isEmpty() || origin == "null"_s || (media.screen && media.screens.isEmpty())) {
        completion(false, { }, false);
        return;
    }

    ASCIILiteral permission = media.screen ? "screen"_s
        : media.camera && media.microphone ? "camera-microphone"_s
        : media.camera ? "camera"_s : "microphone"_s;
    const uint64_t identifier = ++m_lastRequest;
    BMessage message(B_WEBKIT_PERMISSION_REQUESTED);
    message.AddUInt64("identifier", identifier);
    message.AddString("permission", permission.characters());
    message.AddString("origin", makeUTF8CString(origin).legacyCStringPointer());
    message.AddBool("private", m_private);
    if (media.screen) {
        message.AddBool("audio", media.screenAudio);
        for (auto& [id, label] : media.screens) {
            message.AddString("device_id", makeUTF8CString(id).legacyCStringPointer());
            message.AddString("device_label", makeUTF8CString(label).legacyCStringPointer());
        }
    }
    if (view.IsValid())
        message.AddMessenger("view", view);
    m_pending.add(identifier, Pending { media.camera ? Kind::Camera : Kind::Microphone, origin, { }, { }, WTF::move(completion) });
    if (!post(message)) {
        if (auto request = m_pending.take(identifier); request.screenCompletion)
            request.screenCompletion(false, { }, false);
    }
}

void SitePermissionsHaiku::requestUSB(const String& origin, const BMessenger& view,
    Vector<std::pair<String, String>>&& devices, MediaCompletion&& completion, ASCIILiteral permission)
{
    ASSERT(RunLoop::isMain());
    if (m_shutdown || !m_listener.IsValid() || origin.isEmpty() || origin == "null"_s || devices.isEmpty()) {
        completion(false, { });
        return;
    }
    const uint64_t identifier = ++m_lastRequest;
    BMessage message(B_WEBKIT_PERMISSION_REQUESTED);
    message.AddUInt64("identifier", identifier);
    message.AddString("permission", permission.characters());
    message.AddString("origin", makeUTF8CString(origin).legacyCStringPointer());
    message.AddBool("private", m_private);
    if (view.IsValid())
        message.AddMessenger("view", view);
    for (auto& [id, label] : devices) {
        message.AddString("device_id", makeUTF8CString(id).legacyCStringPointer());
        message.AddString("device_label", makeUTF8CString(label).legacyCStringPointer());
    }
    m_pending.add(identifier, Pending { Kind::Camera, origin, { }, WTF::move(completion) });
    if (!post(message)) {
        if (auto request = m_pending.take(identifier); request.mediaCompletion)
            request.mediaCompletion(false, { });
    }
}

void SitePermissionsHaiku::requestBluetooth(const String& origin, const BMessenger& view,
    Vector<std::pair<String, String>>&& devices, MediaCompletion&& completion)
{
    ASSERT(RunLoop::isMain());
    if (m_shutdown || !m_listener.IsValid() || origin.isEmpty() || origin == "null"_s || devices.isEmpty()) {
        completion(false, { });
        return;
    }
    const uint64_t identifier = ++m_lastRequest;
    BMessage message(B_WEBKIT_PERMISSION_REQUESTED);
    message.AddUInt64("identifier", identifier);
    message.AddString("permission", "bluetooth");
    message.AddString("origin", makeUTF8CString(origin).legacyCStringPointer());
    message.AddBool("private", m_private);
    if (view.IsValid())
        message.AddMessenger("view", view);
    for (auto& [id, label] : devices) {
        message.AddString("device_id", makeUTF8CString(id).legacyCStringPointer());
        message.AddString("device_label", makeUTF8CString(label).legacyCStringPointer());
    }
    m_pending.add(identifier, Pending { Kind::Camera, origin, { }, WTF::move(completion) });
    m_bluetoothViews.add(identifier, view);
    if (!post(message)) {
        m_bluetoothViews.remove(identifier);
        if (auto request = m_pending.take(identifier); request.mediaCompletion)
            request.mediaCompletion(false, { });
    }
}

void SitePermissionsHaiku::cancelBluetoothRequests(const BMessenger& view)
{
    ASSERT(RunLoop::isMain());
    Vector<uint64_t> identifiers;
    for (auto& entry : m_bluetoothViews) if (entry.value == view) identifiers.append(entry.key);
    for (auto identifier : identifiers) {
        m_bluetoothViews.remove(identifier);
        BMessage message(B_WEBKIT_PERMISSION_CANCELLED);
        message.AddUInt64("identifier", identifier);
        post(message);
        if (auto request = m_pending.take(identifier); request.mediaCompletion)
            request.mediaCompletion(false, { });
    }
}

std::optional<WebCore::PermissionState> SitePermissionsHaiku::query(Kind kind, const String& origin) const
{
    if (auto saved = decision(kind, origin))
        return *saved ? WebCore::PermissionState::Granted : WebCore::PermissionState::Denied;
    return WebCore::PermissionState::Prompt;
}

bool SitePermissionsHaiku::showNotification(WebPageProxy* page, WebNotification& notification)
{
    ASSERT(RunLoop::isMain());
    if (m_shutdown || !m_listener.IsValid())
        return false;
    const uint64_t identifier = notification.identifier().toUInt64();
    BMessage message(B_WEBKIT_NOTIFICATION_SHOW);
    message.AddUInt64("identifier", identifier);
    message.AddString("title", makeUTF8CString(notification.title()).legacyCStringPointer());
    message.AddString("body", makeUTF8CString(notification.body()).legacyCStringPointer());
    message.AddString("tag", makeUTF8CString(notification.tag()).legacyCStringPointer());
    message.AddString("icon_url", makeUTF8CString(notification.iconURL()).legacyCStringPointer());
    message.AddString("lang", makeUTF8CString(notification.lang()).legacyCStringPointer());
    message.AddString("origin", makeUTF8CString(notification.origin().securityOrigin().toString()).legacyCStringPointer());
    message.AddBool("rtl", notification.dir() == WebCore::NotificationDirection::Rtl);
    message.AddBool("silent", notification.data().silent.value_or(false));
    if (page) {
        if (auto* view = static_cast<WebView*>(page->pageClient())) {
            if (auto native = view->nativeView(); native.IsValid())
                message.AddMessenger("view", native);
        }
    }
    if (!post(message))
        return false;
    m_notifications.set(identifier, notification.identifier());
    // A page's notification belongs to the process pool's manager, a service
    // worker's to WebKit's one for service workers; identifiers are unique
    // across both, and each ignores the other's.
    if (RefPtr manager = m_processPool.supplement<WebNotificationManagerProxy>())
        manager->providerDidShowNotification(notification.identifier());
    WebNotificationManagerProxy::serviceWorkerManagerSingleton().providerDidShowNotification(notification.identifier());
    return true;
}

void SitePermissionsHaiku::cancelNotification(WebNotification& notification)
{
    const uint64_t identifier = notification.identifier().toUInt64();
    if (!m_notifications.remove(identifier))
        return;
    BMessage message(B_WEBKIT_NOTIFICATION_CLOSE);
    message.AddUInt64("identifier", identifier);
    post(message);
}

void SitePermissionsHaiku::forgetNotification(WebNotification& notification)
{
    m_notifications.remove(notification.identifier().toUInt64());
}

void SitePermissionsHaiku::notificationClicked(uint64_t identifier)
{
    ASSERT(RunLoop::isMain());
    auto found = m_notifications.find(identifier);
    if (found == m_notifications.end())
        return;
    if (RefPtr manager = m_processPool.supplement<WebNotificationManagerProxy>())
        manager->providerDidClickNotification(found->value);
    // A service worker's: its notificationclick event.
    WebNotificationManagerProxy::serviceWorkerManagerSingleton().providerDidClickNotification(found->value);
}

void SitePermissionsHaiku::notificationClosed(uint64_t identifier)
{
    ASSERT(RunLoop::isMain());
    auto found = m_notifications.find(identifier);
    if (found == m_notifications.end())
        return;
    const uint64_t raw = found->value.toUInt64();
    m_notifications.remove(found);
    Ref identifiers = API::Array::create({ RefPtr<API::Object> { API::UInt64::create(raw) } });
    if (RefPtr manager = m_processPool.supplement<WebNotificationManagerProxy>())
        manager->providerDidCloseNotifications(identifiers.ptr());
    WebNotificationManagerProxy::serviceWorkerManagerSingleton().providerDidCloseNotifications(identifiers.ptr());
}

void SitePermissionsHaiku::geolocationStart(WebGeolocationManagerProxy& manager)
{
    ASSERT(RunLoop::isMain());
    m_geolocation = &manager;
    BMessage message(B_WEBKIT_GEOLOCATION_START);
    message.AddBool("high_accuracy", m_highAccuracy);
    if (!post(message)) {
        m_geolocation = nullptr;
        manager.providerDidFailToDeterminePosition("Location is not available"_s);
    }
}

void SitePermissionsHaiku::geolocationStop()
{
    ASSERT(RunLoop::isMain());
    if (!m_geolocation)
        return;
    m_geolocation = nullptr;
    BMessage message(B_WEBKIT_GEOLOCATION_STOP);
    post(message);
}

void SitePermissionsHaiku::geolocationAccuracy(bool high)
{
    m_highAccuracy = high;
    if (!m_geolocation)
        return;
    BMessage message(B_WEBKIT_GEOLOCATION_START);
    message.AddBool("high_accuracy", high);
    post(message);
}

void SitePermissionsHaiku::setPosition([[maybe_unused]] double latitude, [[maybe_unused]] double longitude, [[maybe_unused]] double accuracy, [[maybe_unused]] double timestamp)
{
    ASSERT(RunLoop::isMain());
#if ENABLE(GEOLOCATION)
    if (!m_geolocation)
        return;
    Ref position = WebGeolocationPosition::create(WebCore::GeolocationPositionData(timestamp, latitude, longitude, accuracy));
    m_geolocation->providerDidChangePosition(position.ptr());
#endif
}

void SitePermissionsHaiku::positionUnavailable(const String& message)
{
    ASSERT(RunLoop::isMain());
    if (m_geolocation)
        m_geolocation->providerDidFailToDeterminePosition(message);
}

} // namespace WebKit
