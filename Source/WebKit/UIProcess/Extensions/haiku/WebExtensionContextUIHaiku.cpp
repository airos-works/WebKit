/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */

// The browser's own parts that extensions reach, in the UI process:
// runtime.openOptionsPage, pageAction, action.getUserSettings, omnibox,
// theme, notifications, commands.openShortcutSettings and sidePanel's
// per-tab options and layout. The web process sends each call as
// "summit.NAMESPACE.METHOD" in the SidebarActionHaiku message
// (WebExtensionContextBrowserCommandsHaiku.cpp), and the browser reports its
// side with BWebKitContext::NotifyExtensionUIEvent (nativeUIEventHaiku).

#include "config.h"
#include "WebExtensionContext.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "SummitHaikuTypes.h"
#include "WebExtension.h"
#include "WebExtensionAction.h"
#include "WebExtensionContextProxyMessages.h"
#include "WebExtensionContextMenusHaiku.h"
#include "WebExtensionController.h"
#include "WebExtensionPermission.h"
#include "WebExtensionTab.h"
#include "WebExtensionUtilities.h"
#include "WebExtensionWindow.h"
#include "WebPageProxy.h"
#include "WebKitContext.h"
#include <WebCore/GraphicsContext.h>
#include <WebCore/Icon.h>
#include <WebCore/ImageBuffer.h>
#include <WebCore/PixelBuffer.h>
#include <wtf/HashMap.h>
#include <wtf/JSONValues.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/UUID.h>
#include <wtf/text/MakeString.h>
#if PLATFORM(HAIKU)
#include <Application.h>
#include <Bitmap.h>
#include <Handler.h>
#include <Notification.h>
#include <Roster.h>
#include <String.h>
#endif

namespace WebKit {

using SummitUICompletionHaiku = CompletionHandler<void(std::expected<String, WebExtensionError>&&)>;

// What an extension's calls leave in the browser, kept by the UI process so
// every process of the extension (and a restarted service worker) sees it.
struct SummitUIStateHaiku {
    std::optional<bool> isOnToolbar;
    // The notifications on screen (or not yet closed), with their options.
    Vector<std::pair<String, Ref<JSON::Object>>> notifications;
    // sidePanel.setOptions({tabId}) per tab: {path?, enabled}.
    HashMap<uint64_t, Ref<JSON::Object>> sidePanelTabs;
    // The browser's colours this extension last heard of (theme.onUpdated).
    String reportedThemeColors;
};

static HashMap<uint64_t, SummitUIStateHaiku>& summitUIStatesHaiku()
{
    static NeverDestroyed<HashMap<uint64_t, SummitUIStateHaiku>> states;
    return states;
}

static SummitUIStateHaiku& summitUIStateHaiku(const WebExtensionContext& context)
{
    return summitUIStatesHaiku().ensure(context.identifier().toUInt64(), [] { return SummitUIStateHaiku { }; }).iterator->value;
}

// Firefox's theme: the browser's colours (theme.changed), and the theme an
// extension applied over them (theme.update, a static theme), with its owner.
struct SummitThemeHaiku {
    RefPtr<JSON::Object> browserColors;
    RefPtr<JSON::Object> extensionTheme;
    uint64_t owner { 0 };
};

static SummitThemeHaiku& summitThemeHaiku()
{
    static NeverDestroyed<SummitThemeHaiku> theme;
    return theme;
}

static Ref<JSON::Object> currentThemeHaiku()
{
    auto& theme = summitThemeHaiku();
    if (theme.extensionTheme)
        return *theme.extensionTheme;
    Ref result = JSON::Object::create();
    result->setObject("colors"_s, theme.browserColors ? Ref { *theme.browserColors } : JSON::Object::create());
    result->setObject("images"_s, JSON::Object::create());
    result->setObject("properties"_s, JSON::Object::create());
    return result;
}

static std::optional<WebExtensionTabIdentifier> tabArgumentHaiku(const JSON::Object& arguments)
{
    auto number = arguments.getDouble("tabId"_s);
    auto tab = number ? toWebExtensionTabIdentifier(*number) : std::nullopt;
    return isValid(tab) ? tab : std::nullopt;
}

void WebExtensionContext::fireEventWithJSONArgumentsHaiku(WebExtensionEventListenerType type, const String& argumentsJSON)
{
    if (!isLoaded())
        return;
    auto loadIdentifier = privilegedIdentifier();
    // As tabGroups' and debugger's events: DispatchHistoryEventHaiku carries
    // a JSON array of the listener's arguments.
    wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [this, protectedThis = Ref { *this }, type, json = argumentsJSON, loadIdentifier] {
        if (!isLoaded() || privilegedIdentifier() != loadIdentifier)
            return;
        sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchHistoryEventHaiku(type, json));
    });
}

static void fireJSONEventHaiku(WebExtensionContext& context, WebExtensionEventListenerType type, std::initializer_list<Ref<JSON::Value>> values)
{
    Ref arguments = JSON::Array::create();
    for (auto& value : values)
        arguments->pushValue(value.copyRef());
    context.fireEventWithJSONArgumentsHaiku(type, arguments->toJSONString());
}

// options_ui.open_in_tab (Chrome's options_page always opens in a tab).
bool WebExtensionContext::optionsPageOpensInTabHaiku()
{
    RefPtr manifest = protect(extension())->manifestObject();
    RefPtr options = manifest ? manifest->getObject("options_ui"_s) : nullptr;
    if (!options)
        return true;
    return options->getBoolean("open_in_tab"_s).value_or(false);
}

// ---- runtime.openOptionsPage ----

static void openOptionsPageHaiku(WebExtensionContext& context, SummitUICompletionHaiku&& completion)
{
    static constexpr auto apiName = "runtime.openOptionsPage()"_s;
    auto url = context.optionsPageURL();
    if (url.isEmpty() || !url.isValid()) {
        completion(toWebExtensionError(apiName, nullString(), "no options page is specified in the manifest"_s));
        return;
    }
    // A tab already showing it comes to the front (as in Chrome and Firefox).
    for (Ref tab : context.openTabs(WebExtensionContext::IgnoreExtensionAccess::Yes)) {
        auto tabURL = tab->url();
        tabURL.removeFragmentIdentifier();
        if (tabURL != url)
            continue;
        RefPtr window = tab->window();
        tab->activate([window, completion = WTF::move(completion)](std::expected<void, WebExtensionError>&& result) mutable {
            if (!result) {
                completion(std::unexpected(result.error()));
                return;
            }
            if (!window) {
                completion(String { "null"_s });
                return;
            }
            window->focus([completion = WTF::move(completion)](std::expected<void, WebExtensionError>&&) mutable {
                completion(String { "null"_s });
            });
        });
        return;
    }
    BMessage message(B_WEBKIT_BROWSER_COMMAND);
    if (message.AddUInt32("command", B_WEBKIT_BROWSER_OPEN_TAB) != B_OK || message.AddBool("active", true) != B_OK
        || message.AddInt32("index", -1) != B_OK || message.AddString("url", makeUTF8CString(url.string()).legacyCStringPointer()) != B_OK) {
        completion(toWebExtensionError(apiName, nullString(), "out of memory"_s));
        return;
    }
    if (RefPtr window = context.frontmostWindow(WebExtensionContext::IgnoreExtensionAccess::Yes))
        context.addNativeBrowserCommandWindow(message, *window);
    context.sendNativeBrowserCommand(WTF::move(message), apiName, [completion = WTF::move(completion)](WebExtensionContext::NativeBrowserCommandResult&& result) mutable {
        if (!result) {
            completion(std::unexpected(result.error()));
            return;
        }
        completion(String { "null"_s });
    });
}

// ---- pageAction ----

static void pageActionHaiku(WebExtensionContext& context, const String& method, JSON::Object& arguments, SummitUICompletionHaiku&& completion)
{
    auto apiName = makeString("pageAction."_s, method, "()"_s);
    if (!context.hasPageActionHaiku()) {
        completion(toWebExtensionError(apiName, nullString(), "the extension has no page_action"_s));
        return;
    }
    auto tabIdentifier = tabArgumentHaiku(arguments);
    RefPtr tab = tabIdentifier ? context.getTab(*tabIdentifier) : nullptr;
    if (!tab || !tab->isOpen() || !tab->extensionHasAccess()) {
        completion(toWebExtensionError(apiName, nullString(), "tab not found"_s));
        return;
    }
    if (method == "show"_s || method == "hide"_s) {
        context.getOrCreatePageAction(tab.get())->setEnabled(method == "show"_s);
        completion(String { "null"_s });
        return;
    }
    if (method == "isShown"_s) {
        completion(JSON::Value::create(context.getPageAction(tab.get())->isEnabled())->toJSONString());
        return;
    }
    if (method == "getTitle"_s) {
        completion(JSON::Value::create(context.getPageAction(tab.get())->label(WebExtensionAction::FallbackWhenEmpty::Yes))->toJSONString());
        return;
    }
    if (method == "getPopup"_s) {
        auto path = context.getPageAction(tab.get())->popupPath();
        completion(JSON::Value::create(path.isEmpty() ? emptyString() : URL { context.baseURL(), path }.string())->toJSONString());
        return;
    }
    if (method == "setTitle"_s || method == "setPopup"_s) {
        auto key = method == "setTitle"_s ? "title"_s : "popup"_s;
        RefPtr value = arguments.getValue(key);
        if (!value || (value->type() != JSON::Value::Type::Null && value->asString().isNull())) {
            completion(toWebExtensionError(apiName, key, "a string or null is expected"_s));
            return;
        }
        Ref action = context.getOrCreatePageAction(tab.get());
        // null restores the manifest's; "" in setPopup turns the popup off.
        auto text = value->type() == JSON::Value::Type::Null ? nullString() : value->asString();
        if (method == "setTitle"_s)
            action->setLabel(text);
        else
            action->setPopupPath(text);
        completion(String { "null"_s });
        return;
    }
    if (method == "setIcon"_s) {
        RefPtr icons = arguments.getObject("icons"_s);
        if (icons) {
            Ref extension = context.extension();
            for (auto& dimension : icons->keys()) {
                if (!extension->iconForPath(icons->getString(dimension), { 16, 16 })) {
                    completion(toWebExtensionError(apiName, "path"_s, "icon resource could not be decoded"_s));
                    return;
                }
            }
        }
        context.getOrCreatePageAction(tab.get())->setIcons(WTF::move(icons));
        completion(String { "null"_s });
        return;
    }
    if (method == "openPopup"_s) {
        Ref action = context.getOrCreatePageAction(tab.get());
        if (!action->isEnabled() || !action->presentsPopup()) {
            completion(toWebExtensionError(apiName, nullString(), "the page action has no popup to open"_s));
            return;
        }
        context.performPageActionHaiku(*tab, { });
        completion(String { "null"_s });
        return;
    }
    completion(toWebExtensionError(apiName, nullString(), "it is not implemented"_s));
}

// ---- notifications ----

#if PLATFORM(HAIKU)
static constexpr uint32 notificationActivatedHaiku = 'SXna';
static constexpr uint32 notificationClosedHaiku = 'SXnc';
static void notificationReplyHaiku(uint64_t contextIdentifier, const String& notification, bool activated, int32 button, bool byUser);

// The notification server's answers (air/OS: docs/airos/NOTIFICATIONS.md),
// on the application's looper.
class NotificationRepliesHaiku final : public BHandler {
public:
    NotificationRepliesHaiku()
        : BHandler("extension notification replies")
    {
    }

    static BMessenger messenger()
    {
        static NotificationRepliesHaiku* replies = [] () -> NotificationRepliesHaiku* {
            if (!be_app || !be_app->Lock())
                return nullptr;
            auto* handler = new NotificationRepliesHaiku;
            be_app->AddHandler(handler);
            be_app->Unlock();
            return handler;
        }();
        return replies ? BMessenger(replies) : BMessenger();
    }

    void MessageReceived(BMessage* message) final
    {
        if (message->what != notificationActivatedHaiku && message->what != notificationClosedHaiku) {
            BHandler::MessageReceived(message);
            return;
        }
        auto context = message->GetUInt64("context", 0);
        auto identifier = String::fromUTF8(message->GetString("id", "")).isolatedCopy();
        bool activated = message->what == notificationActivatedHaiku;
        auto button = message->GetInt32("button", 0);
        bool byUser = message->GetBool("by_user", false);
        RunLoop::mainSingleton().dispatch([context, identifier = WTF::move(identifier), activated, button, byUser] {
            notificationReplyHaiku(context, identifier, activated, button, byUser);
        });
    }
};

static std::unique_ptr<BBitmap> bitmapForIconHaiku(RefPtr<WebCore::Icon> icon, int size)
{
    if (!icon)
        return nullptr;
    RefPtr buffer = WebCore::ImageBuffer::create({ static_cast<float>(size), static_cast<float>(size) }, WebCore::RenderingMode::Unaccelerated,
        WebCore::RenderingPurpose::DOM, 1, WebCore::ColorSpace::SRGB(), WebCore::PixelFormat::BGRA8);
    if (!buffer)
        return nullptr;
    icon->paint(buffer->context(), { 0, 0, static_cast<float>(size), static_cast<float>(size) });
    auto pixels = buffer->getPixelBuffer({ WebCore::AlphaPremultiplication::Unpremultiplied, WebCore::PixelFormat::BGRA8, WebCore::ColorSpace::SRGB() }, { 0, 0, size, size });
    if (!pixels || pixels->bytes().size() != static_cast<size_t>(size * size * 4))
        return nullptr;
    auto bitmap = std::make_unique<BBitmap>(BRect(0, 0, size - 1, size - 1), B_RGBA32);
    if (bitmap->InitCheck() != B_OK)
        return nullptr;
    auto* bits = static_cast<uint8*>(bitmap->Bits());
    for (int row = 0; row < size; ++row)
        memcpy(bits + row * bitmap->BytesPerRow(), pixels->bytes().data() + row * size * 4, size * 4);
    return bitmap;
}

// The picture of an icon or image URL (a file of the extension or a data:
// URL), as a BBitmap of size pixels.
static std::unique_ptr<BBitmap> notificationBitmapHaiku(WebExtensionContext& context, const String& path, int size)
{
    if (path.isEmpty())
        return nullptr;
    URL url { context.baseURL(), path };
    String resource = path;
    if (!path.startsWith("data:"_s)) {
        if (!url.isValid() || url.protocol() != context.baseURL().protocol() || url.host() != context.baseURL().host())
            return nullptr;
        resource = url.path().toString();
    }
    auto icon = protect(context.extension())->iconForPath(resource, { static_cast<float>(size), static_cast<float>(size) });
    return icon ? bitmapForIconHaiku(icon->ptr(), size) : nullptr;
}
#endif

// Show (or replace) a notification: the native notification server on
// Haiku; the app on other ports (NotificationsEmbedderHaiku's "present").
static void presentNotificationHaiku(WebExtensionContext& context, const String& identifier, const JSON::Object& options)
{
#if PLATFORM(HAIKU)
    auto type = options.getString("type"_s);
    auto content = options.getString("message"_s);
    // list: the items' "title: message" lines under the message.
    if (RefPtr items = options.getArray("items"_s); items && type == "list"_s) {
        for (auto& item : *items) {
            if (RefPtr object = item->asObject())
                content = makeString(content, content.isEmpty() ? ""_s : "\n"_s, object->getString("title"_s), ": "_s, object->getString("message"_s));
        }
    }
    if (auto contextMessage = options.getString("contextMessage"_s); !contextMessage.isEmpty())
        content = makeString(content, '\n', contextMessage);
    bool progress = type == "progress"_s;
    BNotification notification(progress ? B_PROGRESS_NOTIFICATION
        : options.getInteger("priority"_s).value_or(0) >= 2 ? B_IMPORTANT_NOTIFICATION : B_INFORMATION_NOTIFICATION);
    notification.SetGroup(BString(makeUTF8CString(protect(context.extension())->displayName()).legacyCStringPointer()));
    notification.SetTitle(BString(makeUTF8CString(options.getString("title"_s)).legacyCStringPointer()));
    notification.SetContent(BString(makeUTF8CString(content).legacyCStringPointer()));
    if (progress)
        notification.SetProgress(std::clamp(options.getDouble("progress"_s).value_or(0), 0.0, 100.0) / 100);
    // Reusing the message identifier replaces a visible notification in place.
    notification.SetMessageID(BString(makeUTF8CString(makeString(context.uniqueIdentifier(), ':', identifier)).legacyCStringPointer()));
    // The server draws one picture: an image notification's image (larger),
    // otherwise the icon (Chrome's iconUrl, Firefox's iconUrl).
    std::unique_ptr<BBitmap> picture;
    if (type == "image"_s)
        picture = notificationBitmapHaiku(context, options.getString("imageUrl"_s), 64);
    if (!picture)
        picture = notificationBitmapHaiku(context, options.getString("iconUrl"_s), 32);
    if (!picture)
        picture = bitmapForIconHaiku(protect(context.extension())->icon({ 32, 32 }), 32);
    if (picture)
        notification.SetIcon(picture.get());
    // A click on a stock Haiku server starts the browser again with these
    // (Summit hands them to BWebKitContext::ExtensionNotificationClicked).
    app_info info;
    if (be_app && be_app->GetAppInfo(&info) == B_OK) {
        notification.SetOnClickFile(&info.ref);
        notification.AddOnClickArg("--summit-extension-notification-click");
        notification.AddOnClickArg(BString(makeUTF8CString(context.uniqueIdentifier()).legacyCStringPointer()));
        notification.AddOnClickArg(BString(makeUTF8CString(identifier).legacyCStringPointer()));
        notification.AddOnClickArg(BString(makeUTF8CString(options.getString("title"_s)).legacyCStringPointer()));
    }
    BMessage request('nssm');
    if (notification.Archive(&request) != B_OK)
        return;
    // requireInteraction stays until the user acts (a day); priority 2
    // stays longer, -1 and -2 go sooner, as Chrome ranks them.
    auto priority = options.getInteger("priority"_s).value_or(0);
    if (options.getBoolean("requireInteraction"_s).value_or(false))
        request.AddInt64("timeout", 24LL * 60 * 60 * 1000000);
    else if (priority >= 2)
        request.AddInt64("timeout", 25LL * 1000000);
    else if (priority < 0)
        request.AddInt64("timeout", 3LL * 1000000);
    BMessenger replies = NotificationRepliesHaiku::messenger();
    if (replies.IsValid()) {
        request.AddMessenger("_reply:target", replies);
        BMessage activated(notificationActivatedHaiku);
        activated.AddUInt64("context", context.identifier().toUInt64());
        activated.AddString("id", makeUTF8CString(identifier).legacyCStringPointer());
        request.AddMessage("_reply:activated", &activated);
        BMessage closed(activated);
        closed.what = notificationClosedHaiku;
        request.AddMessage("_reply:closed", &closed);
        if (RefPtr buttons = options.getArray("buttons"_s)) {
            for (size_t i = 0; i < std::min<size_t>(buttons->length(), 2); ++i) {
                RefPtr button = buttons->get(i)->asObject();
                auto title = button ? button->getString("title"_s) : String();
                if (title.isEmpty())
                    break;
                request.AddString("_buttons", makeUTF8CString(title).legacyCStringPointer());
            }
        }
    }
    BMessenger("application/x-vnd.Haiku-notification_server").SendMessage(&request);
#else
    context.notificationsEmbedderHaiku("present"_s, identifier, options.toJSONString());
#endif
}

#if PLATFORM(HAIKU)
static void notificationReplyHaiku(uint64_t contextIdentifier, const String& notification, bool activated, int32 button, bool byUser)
{
    if (!contextIdentifier)
        return;
    RefPtr context = WebExtensionContext::get(WebExtensionContextIdentifier(contextIdentifier));
    if (!context || !context->isLoaded() || notification.isEmpty() || !context->hasPermission(WebExtensionPermission::notifications()))
        return;
    if (activated) {
        // 0 is the notification itself, buttons count from 1.
        auto type = button > 0 ? WebExtensionEventListenerType::NotificationsOnButtonClicked : WebExtensionEventListenerType::NotificationsOnClicked;
        auto loadIdentifier = context->privilegedIdentifier();
        context->wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [context, type, notification, button, loadIdentifier] {
            if (!context->isLoaded() || context->privilegedIdentifier() != loadIdentifier)
                return;
            context->sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchNotificationsEventHaiku(type, notification, button > 0 ? button - 1 : 0));
        });
        return;
    }
    context->notificationClosedHaiku(notification, byUser);
}
#endif

void WebExtensionContext::notificationClosedHaiku(const String& notification, bool byUser)
{
    // Gone from the screen: closed by the user or timed out. clear() already
    // sent onClosed for the notifications it took away.
    if (!isLoaded() || notification.isEmpty() || !hasPermission(WebExtensionPermission::notifications()))
        return;
    auto& list = summitUIStateHaiku(*this).notifications;
    if (!list.removeFirstMatching([&](auto& entry) { return entry.first == notification; }))
        return;
    fireJSONEventHaiku(*this, WebExtensionEventListenerType::NotificationsOnClosed, { JSON::Value::create(notification), JSON::Value::create(byUser) });
}

static std::optional<String> validateNotificationOptionsHaiku(const JSON::Object& options, bool creating)
{
    static constexpr std::array types { "basic"_s, "image"_s, "list"_s, "progress"_s };
    for (auto key : { "type"_s, "title"_s, "message"_s, "contextMessage"_s, "iconUrl"_s, "imageUrl"_s, "appIconMaskUrl"_s }) {
        if (RefPtr value = options.getValue(key); value && value->asString().isNull())
            return makeString(key, " must be a string"_s);
    }
    if (creating && (options.getString("title"_s).isNull() || options.getString("message"_s).isNull()))
        return String { "title and message are required"_s };
    if (auto type = options.getString("type"_s); !type.isNull() && std::ranges::find(types, type) == types.end())
        return String { "type must be 'basic', 'image', 'list' or 'progress'"_s };
    if (RefPtr value = options.getValue("priority"_s)) {
        auto number = value->asDouble();
        if (!number || *number < -2 || *number > 2)
            return String { "priority must be from -2 to 2"_s };
    }
    if (RefPtr value = options.getValue("progress"_s)) {
        auto number = value->asDouble();
        if (!number || *number < 0 || *number > 100)
            return String { "progress must be from 0 to 100"_s };
    }
    for (auto key : { "requireInteraction"_s, "silent"_s, "isClickable"_s, "renotify"_s }) {
        if (RefPtr value = options.getValue(key); value && !value->asBoolean())
            return makeString(key, " must be a boolean"_s);
    }
    if (RefPtr value = options.getValue("eventTime"_s); value && !value->asDouble())
        return String { "eventTime must be a number"_s };
    for (auto key : { "buttons"_s, "items"_s }) {
        if (RefPtr value = options.getValue(key); value && !value->asArray())
            return makeString(key, " must be an array"_s);
    }
    if (RefPtr items = options.getArray("items"_s)) {
        for (auto& item : *items) {
            RefPtr object = item->asObject();
            if (!object || object->getString("title"_s).isNull() || object->getString("message"_s).isNull())
                return String { "each item needs a title and a message"_s };
        }
    }
    return std::nullopt;
}

static void notificationsHaiku(WebExtensionContext& context, const String& method, JSON::Object& arguments, SummitUICompletionHaiku&& completion)
{
    auto apiName = makeString("notifications."_s, method, "()"_s);
    if (!context.hasPermission(WebExtensionPermission::notifications())) {
        completion(toWebExtensionError(apiName, nullString(), "the extension has no notifications permission"_s));
        return;
    }
    auto& list = summitUIStateHaiku(context).notifications;
    auto identifier = arguments.getString("id"_s);
    if (method == "create"_s || method == "update"_s) {
        RefPtr options = arguments.getObject("options"_s);
        if (!options) {
            completion(toWebExtensionError(apiName, "options"_s, "an object is expected"_s));
            return;
        }
        bool creating = method == "create"_s;
        if (auto error = validateNotificationOptionsHaiku(*options, creating)) {
            completion(toWebExtensionError(apiName, "options"_s, *error));
            return;
        }
        auto index = list.findIf([&](auto& entry) { return entry.first == identifier; });
        if (!creating && index == notFound) {
            completion(JSON::Value::create(false)->toJSONString());
            return;
        }
        if (creating && identifier.isEmpty())
            identifier = WTF::UUID::createVersion4().toString();
        Ref current = creating || index == notFound ? JSON::Object::create() : list[index].second.copyRef();
        if (creating)
            current->setString("type"_s, "basic"_s);
        for (auto& key : options->keys()) {
            if (RefPtr value = options->getValue(key))
                current->setValue(key, value.releaseNonNull());
        }
        if (!current->getValue("eventTime"_s))
            current->setDouble("eventTime"_s, WallTime::now().secondsSinceEpoch().milliseconds());
        if (index == notFound)
            list.append({ identifier, current.copyRef() });
        else
            list[index].second = current.copyRef();
        presentNotificationHaiku(context, identifier, current);
        if (creating) {
            completion(JSON::Value::create(identifier)->toJSONString());
            fireJSONEventHaiku(context, WebExtensionEventListenerType::NotificationsOnShown, { JSON::Value::create(identifier) });
        } else
            completion(JSON::Value::create(true)->toJSONString());
        return;
    }
    if (method == "clear"_s) {
        bool removed = list.removeFirstMatching([&](auto& entry) { return entry.first == identifier; });
#if PLATFORM(HAIKU)
        // The server has no remove message: a notification with the same
        // message identifier replaces the shown one, and a 1 ms timeout takes
        // the replacement away (it carries no reply targets).
        if (removed) {
            BNotification notification(B_INFORMATION_NOTIFICATION);
            notification.SetGroup(BString(makeUTF8CString(protect(context.extension())->displayName()).legacyCStringPointer()));
            notification.SetTitle(" ");
            notification.SetMessageID(BString(makeUTF8CString(makeString(context.uniqueIdentifier(), ':', identifier)).legacyCStringPointer()));
            BMessage request('nssm');
            if (notification.Archive(&request) == B_OK) {
                request.AddInt64("timeout", 1000);
                BMessenger("application/x-vnd.Haiku-notification_server").SendMessage(&request);
            }
        }
#else
        if (removed)
            context.notificationsEmbedderHaiku("clear"_s, identifier, String { });
#endif
        completion(JSON::Value::create(removed)->toJSONString());
        if (removed)
            fireJSONEventHaiku(context, WebExtensionEventListenerType::NotificationsOnClosed, { JSON::Value::create(identifier), JSON::Value::create(false) });
        return;
    }
    if (method == "getAll"_s) {
        // Firefox's {id: options}; Chrome's {id: true} reads the same way.
        Ref result = JSON::Object::create();
        for (auto& entry : list)
            result->setObject(entry.first, entry.second.copyRef());
        completion(result->toJSONString());
        return;
    }
    if (method == "getPermissionLevel"_s) {
        // The browser has no per-extension notification setting to deny.
        completion(JSON::Value::create(String("granted"_s))->toJSONString());
        return;
    }
    completion(toWebExtensionError(apiName, nullString(), "it is not implemented"_s));
}

// ---- theme ----

static void sendExtensionUICommandHaiku(WebExtensionContext& context, const String& method, const JSON::Object& arguments, const String& apiName, SummitUICompletionHaiku&& completion)
{
    BMessage message(B_WEBKIT_BROWSER_COMMAND);
    if (message.AddUInt32("command", B_WEBKIT_BROWSER_EXTENSION_UI) != B_OK || message.AddString("method", makeUTF8CString(method).legacyCStringPointer()) != B_OK
        || message.AddString("arguments", makeUTF8CString(arguments.toJSONString()).legacyCStringPointer()) != B_OK) {
        completion(toWebExtensionError(apiName, nullString(), "out of memory"_s));
        return;
    }
    context.sendNativeBrowserQueryHaiku(WTF::move(message), apiName, WTF::move(completion));
}

static void fireThemeUpdatedHaiku(WebExtensionContext& except)
{
    RefPtr controller = except.extensionController();
    if (!controller)
        return;
    Ref info = JSON::Object::create();
    info->setObject("theme"_s, currentThemeHaiku());
    for (Ref context : controller->extensionContexts()) {
        if (context->isLoaded() && context->hasPermission("theme"_s))
            fireJSONEventHaiku(context, WebExtensionEventListenerType::ThemeOnUpdatedHaiku, { info.copyRef() });
    }
}

static void themeHaiku(WebExtensionContext& context, const String& method, JSON::Object& arguments, SummitUICompletionHaiku&& completion)
{
    auto apiName = makeString("theme."_s, method, "()"_s);
    if (method == "getCurrent"_s) {
        completion(currentThemeHaiku()->toJSONString());
        return;
    }
    if (!context.hasPermission("theme"_s) && method != "applyStatic"_s) {
        completion(toWebExtensionError(apiName, nullString(), "the extension has no theme permission"_s));
        return;
    }
    auto& theme = summitThemeHaiku();
    if (method == "update"_s || method == "applyStatic"_s) {
        RefPtr value = arguments.getObject("theme"_s);
        if (!value) {
            completion(toWebExtensionError(apiName, "theme"_s, "an object is expected"_s));
            return;
        }
        // The theme's images name the extension's files.
        Ref stored = JSON::Object::create();
        for (auto key : { "colors"_s, "images"_s, "properties"_s }) {
            RefPtr part = value->getObject(key);
            if (value->getValue(key) && !part) {
                completion(toWebExtensionError(apiName, key, "an object is expected"_s));
                return;
            }
            stored->setObject(key, part ? part.releaseNonNull() : JSON::Object::create());
        }
        theme.extensionTheme = stored.copyRef();
        theme.owner = context.identifier().toUInt64();
        Ref command = JSON::Object::create();
        command->setObject("theme"_s, stored.copyRef());
        command->setString("baseURL"_s, context.baseURL().string());
        sendExtensionUICommandHaiku(context, "theme.update"_s, command, apiName, [completion = WTF::move(completion)](std::expected<String, WebExtensionError>&&) mutable {
            // A browser that cannot draw the theme still keeps and reports it.
            completion(String { "null"_s });
        });
        fireThemeUpdatedHaiku(context);
        return;
    }
    if (method == "reset"_s) {
        // Only the theme this extension applied (Firefox).
        if (!theme.extensionTheme || theme.owner != context.identifier().toUInt64()) {
            completion(String { "null"_s });
            return;
        }
        theme.extensionTheme = nullptr;
        theme.owner = 0;
        sendExtensionUICommandHaiku(context, "theme.reset"_s, JSON::Object::create(), apiName, [completion = WTF::move(completion)](std::expected<String, WebExtensionError>&&) mutable {
            completion(String { "null"_s });
        });
        fireThemeUpdatedHaiku(context);
        return;
    }
    completion(toWebExtensionError(apiName, nullString(), "it is not implemented"_s));
}

// ---- sidePanel per tab ----

// The tab's own options, applied to its window's sidebar when it is the
// active tab: enabled false closes the panel, a path shows that page.
static void applySidePanelTabOptionsHaiku(WebExtensionContext& context, WebExtensionTab& tab, const JSON::Object* options)
{
    RefPtr window = tab.window();
    if (!window || window->activeTab().get() != &tab)
        return;
    Ref target = JSON::Object::create();
    target->setDouble("tabId"_s, toWebAPI(tab.identifier()));
    if (options && !options->getBoolean("enabled"_s).value_or(true)) {
        context.sidebarActionHaiku("sidePanel.close"_s, target->toJSONString(), [](std::expected<String, WebExtensionError>&&) { });
        return;
    }
    // A tab without a path of its own shows the extension's default panel.
    auto path = options ? options->getString("path"_s) : String();
    if (path.isEmpty())
        target->setValue("panel"_s, JSON::Value::null());
    else
        target->setString("panel"_s, path);
    context.sidebarActionHaiku("sidePanel.setPanelHaiku"_s, target->toJSONString(), [](std::expected<String, WebExtensionError>&&) { });
}

static void sidePanelHaiku(WebExtensionContext& context, const String& method, JSON::Object& arguments, SummitUICompletionHaiku&& completion)
{
    auto apiName = makeString("sidePanel."_s, method, "()"_s);
    auto& tabs = summitUIStateHaiku(context).sidePanelTabs;
    if (method == "tabActivated"_s) {
        auto previous = arguments.getDouble("previousTabId"_s);
        auto current = tabArgumentHaiku(arguments);
        RefPtr tab = current ? context.getTab(*current) : nullptr;
        if (!tab) {
            completion(String { "null"_s });
            return;
        }
        auto found = tabs.find(current->toUInt64());
        bool previousHadOptions = previous && tabs.contains(static_cast<uint64_t>(*previous));
        if (found != tabs.end())
            applySidePanelTabOptionsHaiku(context, *tab, found->value.ptr());
        else if (previousHadOptions)
            applySidePanelTabOptionsHaiku(context, *tab, nullptr);
        completion(String { "null"_s });
        return;
    }
    if (!context.hasPermission("sidePanel"_s)) {
        completion(toWebExtensionError(apiName, nullString(), "the extension has no sidePanel permission"_s));
        return;
    }
    if (method == "setTabOptions"_s) {
        auto tabIdentifier = tabArgumentHaiku(arguments);
        RefPtr tab = tabIdentifier ? context.getTab(*tabIdentifier) : nullptr;
        if (!tab || !tab->isOpen() || !tab->extensionHasAccess()) {
            completion(toWebExtensionError(apiName, "tabId"_s, "tab not found"_s));
            return;
        }
        Ref options = tabs.ensure(tabIdentifier->toUInt64(), [] { return JSON::Object::create(); }).iterator->value.copyRef();
        if (RefPtr path = arguments.getValue("path"_s)) {
            URL url { context.baseURL(), path->asString() };
            if (path->asString().isEmpty() || !url.isValid() || url.protocol() != context.baseURL().protocol() || url.host() != context.baseURL().host()) {
                completion(toWebExtensionError(apiName, "path"_s, "it is not a page of the extension"_s));
                return;
            }
            options->setString("path"_s, path->asString());
        }
        if (RefPtr enabled = arguments.getValue("enabled"_s)) {
            if (!enabled->asBoolean()) {
                completion(toWebExtensionError(apiName, "enabled"_s, "a boolean is expected"_s));
                return;
            }
            options->setBoolean("enabled"_s, *enabled->asBoolean());
        }
        applySidePanelTabOptionsHaiku(context, *tab, options.ptr());
        completion(String { "null"_s });
        return;
    }
    if (method == "getTabOptions"_s) {
        auto tabIdentifier = tabArgumentHaiku(arguments);
        auto found = tabIdentifier ? tabs.find(tabIdentifier->toUInt64()) : tabs.end();
        if (found == tabs.end()) {
            // No options of its own: the extension's (Chrome).
            context.sidebarActionHaiku("sidePanel.getOptions"_s, "{}"_s, WTF::move(completion));
            return;
        }
        Ref options = JSON::Object::create();
        options->setBoolean("enabled"_s, found->value->getBoolean("enabled"_s).value_or(true));
        if (auto path = found->value->getString("path"_s); !path.isEmpty())
            options->setString("path"_s, path);
        completion(options->toJSONString());
        return;
    }
    if (method == "getLayout"_s) {
        // Chrome's {side}: where the browser draws its sidebar.
        BMessage message(B_WEBKIT_BROWSER_COMMAND);
        if (message.AddUInt32("command", B_WEBKIT_BROWSER_SIDEBAR) != B_OK || message.AddString("method", "getLayout") != B_OK
            || message.AddString("arguments", "{}") != B_OK) {
            completion(toWebExtensionError(apiName, nullString(), "out of memory"_s));
            return;
        }
        context.sendNativeBrowserQueryHaiku(WTF::move(message), apiName, WTF::move(completion));
        return;
    }
    completion(toWebExtensionError(apiName, nullString(), "it is not implemented"_s));
}

// Firefox's sidebarAction.setIcon: the 16 pixel picture for the sidebar's
// header (SIDEBAR "setIcon" with icon_bgra; none restores the default).
static void sidebarSetIconHaiku(WebExtensionContext& context, JSON::Object& arguments, SummitUICompletionHaiku&& completion)
{
    static constexpr auto apiName = "sidebarAction.setIcon()"_s;
    RefPtr manifest = protect(context.extension())->manifestObject();
    if (!manifest || !manifest->getObject("sidebar_action"_s)) {
        completion(toWebExtensionError(apiName, nullString(), "the extension has no sidebar_action"_s));
        return;
    }
    String path;
    if (RefPtr value = arguments.getValue("path"_s)) {
        if (RefPtr object = value->asObject()) {
            // The size nearest 16 pixels.
            auto best = protect(context.extension())->bestIconSize(*object, 16);
            path = object->getString(String::number(best));
        } else
            path = value->asString();
    }
    BMessage message(B_WEBKIT_BROWSER_COMMAND);
    Ref details = JSON::Object::create();
    if (auto windowId = arguments.getDouble("windowId"_s))
        details->setDouble("windowId"_s, *windowId);
    if (message.AddUInt32("command", B_WEBKIT_BROWSER_SIDEBAR) != B_OK || message.AddString("method", "setIcon") != B_OK
        || message.AddString("arguments", makeUTF8CString(details->toJSONString()).legacyCStringPointer()) != B_OK) {
        completion(toWebExtensionError(apiName, nullString(), "out of memory"_s));
        return;
    }
    if (!path.isEmpty()) {
        if (!path.startsWith("data:"_s)) {
            URL url { context.baseURL(), path };
            if (!url.isValid() || url.host() != context.baseURL().host()) {
                completion(toWebExtensionError(apiName, "path"_s, "it is not a file of the extension"_s));
                return;
            }
            path = url.path().toString();
        }
        auto icon = protect(context.extension())->iconForPath(path, { 16, 16 });
        RefPtr buffer = icon ? WebCore::ImageBuffer::create({ 16, 16 }, WebCore::RenderingMode::Unaccelerated, WebCore::RenderingPurpose::DOM, 1,
            WebCore::ColorSpace::SRGB(), WebCore::PixelFormat::BGRA8) : nullptr;
        if (!buffer) {
            completion(toWebExtensionError(apiName, "path"_s, "icon resource could not be decoded"_s));
            return;
        }
        (*icon)->paint(buffer->context(), { 0, 0, 16, 16 });
        auto pixels = buffer->getPixelBuffer({ WebCore::AlphaPremultiplication::Unpremultiplied, WebCore::PixelFormat::BGRA8, WebCore::ColorSpace::SRGB() }, { 0, 0, 16, 16 });
        if (!pixels || pixels->bytes().size() != 16 * 16 * 4 || message.AddData("icon_bgra", B_RAW_TYPE, pixels->bytes().data(), pixels->bytes().size()) != B_OK) {
            completion(toWebExtensionError(apiName, "path"_s, "icon resource could not be decoded"_s));
            return;
        }
    }
    if (auto windowId = arguments.getDouble("windowId"_s)) {
        auto identifier = toWebExtensionWindowIdentifier(*windowId);
        RefPtr window = identifier ? context.getWindow(*identifier) : nullptr;
        if (!window || !context.addNativeBrowserCommandWindow(message, *window)) {
            completion(toWebExtensionError(apiName, "windowId"_s, "window not found"_s));
            return;
        }
    }
    context.sendNativeBrowserQueryHaiku(WTF::move(message), apiName, [completion = WTF::move(completion)](std::expected<String, WebExtensionError>&&) mutable {
        // A browser that draws no icon in its sidebar accepts it anyway.
        completion(String { "null"_s });
    });
}

// ---- the dispatcher ----

void WebExtensionContext::summitUIHaiku(const String& method, const String& argumentsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    RefPtr value = JSON::Value::parseJSON(argumentsJSON);
    RefPtr arguments = value ? value->asObject() : nullptr;
    auto dot = method.find('.');
    if (!arguments || dot == notFound) {
        completion(toWebExtensionError(makeString(method, "()"_s), nullString(), "invalid arguments"_s));
        return;
    }
    auto space = method.left(dot);
    auto name = method.substring(dot + 1);
    if (method == "runtime.openOptionsPage"_s) {
        openOptionsPageHaiku(*this, WTF::move(completion));
        return;
    }
    if (space == "pageAction"_s) {
        pageActionHaiku(*this, name, *arguments, WTF::move(completion));
        return;
    }
    if (method == "action.getUserSettings"_s) {
        Ref settings = JSON::Object::create();
        settings->setBoolean("isOnToolbar"_s, summitUIStateHaiku(*this).isOnToolbar.value_or(true));
        completion(settings->toJSONString());
        return;
    }
    if (space == "omnibox"_s) {
        auto apiName = makeString("omnibox."_s, name, "()"_s);
        if (!protect(extension())->manifestObject() || !protect(extension())->manifestObject()->getObject("omnibox"_s)) {
            completion(toWebExtensionError(apiName, nullString(), "the extension has no omnibox keyword"_s));
            return;
        }
        if (name != "setDefaultSuggestion"_s && name != "suggest"_s) {
            completion(toWebExtensionError(apiName, nullString(), "it is not implemented"_s));
            return;
        }
        sendExtensionUICommandHaiku(*this, method, *arguments, apiName, WTF::move(completion));
        return;
    }
    if (space == "theme"_s) {
        themeHaiku(*this, name, *arguments, WTF::move(completion));
        return;
    }
    if (space == "notifications"_s) {
        notificationsHaiku(*this, name, *arguments, WTF::move(completion));
        return;
    }
    if (method == "commands.openShortcutSettings"_s) {
        sendExtensionUICommandHaiku(*this, "openShortcutSettings"_s, *arguments, "commands.openShortcutSettings()"_s, WTF::move(completion));
        return;
    }
    if (space == "sidePanel"_s) {
        sidePanelHaiku(*this, name, *arguments, WTF::move(completion));
        return;
    }
    if (method == "menus.overrideContext"_s) {
#if ENABLE(CONTEXT_MENUS)
        auto page = arguments->getDouble("page"_s);
        if (page && *page > 0 && hasPermission("menus.overrideContext"_s))
            setExtensionMenuOverrideHaiku(*this, ObjectIdentifier<WebPageProxyIdentifierType>(static_cast<uint64_t>(*page)), argumentsJSON);
#endif
        completion(String { "null"_s });
        return;
    }
    if (method == "sidebarAction.setIcon"_s) {
        sidebarSetIconHaiku(*this, *arguments, WTF::move(completion));
        return;
    }
    completion(toWebExtensionError(makeString(method, "()"_s), nullString(), "it is not implemented"_s));
}

// ---- what the browser reports ----

void WebExtensionContext::unloadUIHaiku()
{
    // A theme (a static theme or theme.update) goes with its extension.
    auto& theme = summitThemeHaiku();
    if (!theme.extensionTheme || theme.owner != identifier().toUInt64())
        return;
    theme.extensionTheme = nullptr;
    theme.owner = 0;
    sendExtensionUICommandHaiku(*this, "theme.reset"_s, JSON::Object::create(), "theme.reset()"_s, [](std::expected<String, WebExtensionError>&&) { });
    fireThemeUpdatedHaiku(*this);
}

bool WebExtensionContext::isPopupPageHaiku(WebPageProxy& page) const
{
    return m_popupPageActionMap.contains(page);
}

void WebExtensionContext::nativeUIEventHaiku(const String& event, const String& argumentsJSON, std::optional<WebPageProxyIdentifier> page)
{
    if (!isLoaded())
        return;
    RefPtr value = JSON::Value::parseJSON(argumentsJSON);
    RefPtr arguments = value ? value->asObject() : nullptr;
    if (!arguments)
        arguments = JSON::Object::create();
    auto& state = summitUIStateHaiku(*this);
    if (event == "action.userSettings"_s) {
        auto pinned = arguments->getBoolean("isOnToolbar"_s);
        if (!pinned)
            return;
        bool changed = state.isOnToolbar && *state.isOnToolbar != *pinned;
        state.isOnToolbar = *pinned;
        if (changed) {
            Ref change = JSON::Object::create();
            change->setBoolean("isOnToolbar"_s, *pinned);
            fireJSONEventHaiku(*this, WebExtensionEventListenerType::ActionOnUserSettingsChangedHaiku, { WTF::move(change) });
        }
        return;
    }
    if (event.startsWith("omnibox."_s)) {
        RefPtr manifest = protect(extension())->manifestObject();
        if (!manifest || !manifest->getObject("omnibox"_s))
            return;
        auto text = arguments->getString("text"_s);
        if (text.isNull())
            text = emptyString();
        if (event == "omnibox.inputStarted"_s)
            fireJSONEventHaiku(*this, WebExtensionEventListenerType::OmniboxOnInputStartedHaiku, { });
        else if (event == "omnibox.inputChanged"_s)
            fireJSONEventHaiku(*this, WebExtensionEventListenerType::OmniboxOnInputChangedHaiku, { JSON::Value::create(text), JSON::Value::create(arguments->getDouble("request"_s).value_or(0)) });
        else if (event == "omnibox.inputEntered"_s) {
            static constexpr std::array dispositions { "currentTab"_s, "newForegroundTab"_s, "newBackgroundTab"_s };
            auto disposition = arguments->getString("disposition"_s);
            if (std::ranges::find(dispositions, disposition) == dispositions.end())
                disposition = "currentTab"_s;
            fireJSONEventHaiku(*this, WebExtensionEventListenerType::OmniboxOnInputEnteredHaiku, { JSON::Value::create(text), JSON::Value::create(disposition) });
        } else if (event == "omnibox.inputCancelled"_s)
            fireJSONEventHaiku(*this, WebExtensionEventListenerType::OmniboxOnInputCancelledHaiku, { });
        else if (event == "omnibox.deleteSuggestion"_s)
            fireJSONEventHaiku(*this, WebExtensionEventListenerType::OmniboxOnDeleteSuggestionHaiku, { JSON::Value::create(text) });
        return;
    }
    if (event == "sidePanel.opened"_s || event == "sidePanel.closed"_s) {
        if (!hasPermission("sidePanel"_s))
            return;
        // Chrome's PanelOpenedInfo / PanelClosedInfo: {path, windowId, tabId?}.
        Ref info = JSON::Object::create();
        RefPtr tab = page ? getTab(*page) : nullptr;
        if (tab) {
            if (RefPtr window = tab->window())
                info->setDouble("windowId"_s, toWebAPI(window->identifier()));
            if (summitUIStateHaiku(*this).sidePanelTabs.contains(tab->identifier().toUInt64()))
                info->setDouble("tabId"_s, toWebAPI(tab->identifier()));
        }
        auto url = arguments->getString("url"_s);
        auto base = baseURL().string();
        info->setString("path"_s, url.startsWith(base) ? url.substring(base.length()) : url);
        fireJSONEventHaiku(*this, event == "sidePanel.opened"_s ? WebExtensionEventListenerType::SidePanelOnOpenedHaiku : WebExtensionEventListenerType::SidePanelOnClosedHaiku, { WTF::move(info) });
        return;
    }
    if (event == "theme.changed"_s) {
        // One browser theme for all extensions: kept once, reported to each.
        RefPtr colors = arguments->getObject("colors"_s);
        if (!colors)
            return;
        auto& theme = summitThemeHaiku();
        theme.browserColors = colors;
        // The first report (at start) is no change.
        auto json = colors->toJSONString();
        bool changed = !state.reportedThemeColors.isNull() && state.reportedThemeColors != json;
        state.reportedThemeColors = json;
        if (changed && !theme.extensionTheme && hasPermission("theme"_s)) {
            Ref info = JSON::Object::create();
            info->setObject("theme"_s, currentThemeHaiku());
            fireJSONEventHaiku(*this, WebExtensionEventListenerType::ThemeOnUpdatedHaiku, { WTF::move(info) });
        }
        return;
    }
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
