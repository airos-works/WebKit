/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#include "config.h"
#include "WebExtensionContextMenusHaiku.h"

#if ENABLE(WK_WEB_EXTENSIONS) && ENABLE(CONTEXT_MENUS)

#include "ContextMenuContextData.h"
#include "PageLoadState.h"
#include "FrameInfoData.h"
#include "FrameInfoHaiku.h"
#include "WebExtension.h"
#include "WebExtensionContext.h"
#include "WebExtensionController.h"
#include "WebExtensionMenuItem.h"
#include "WebExtensionMenuItemContextParameters.h"
#include "WebExtensionMenuItemParser.h"
#include "WebExtensionPermission.h"
#include "WebExtensionTab.h"
#include "WebHitTestResultData.h"
#include "WebPageProxy.h"
#include "WebsiteDataStore.h"
#include "WebExtensionContextProxyMessages.h"
#include "WebProcessProxy.h"
#include <WebCore/GraphicsContext.h>
#include <WebCore/Icon.h>
#include <WebCore/ImageBuffer.h>
#include <WebCore/PixelBuffer.h>
#include <wtf/JSONValues.h>
#include <wtf/MainThread.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringToIntegerConversion.h>
#include <unordered_map>

namespace WebKit {

// The extension items of the context menu on screen, named by the tokens the
// browser received. Main thread only; a new menu replaces them.
struct ExtensionMenuChoiceHaiku {
    RefPtr<WebExtensionContext> context;
    Ref<WebExtensionMenuItem> item;
    WebExtensionMenuItemContextParameters parameters;
};

static std::unordered_map<uint64_t, ExtensionMenuChoiceHaiku>& extensionMenuChoicesHaiku()
{
    static NeverDestroyed<std::unordered_map<uint64_t, ExtensionMenuChoiceHaiku>> choices;
    return choices.get();
}

// menus.overrideContext(), per page, until the page's next context menu.
struct ExtensionMenuOverrideHaiku {
    WeakPtr<WebExtensionContext> context;
    OptionSet<WebExtensionMenuItemContextType> types;
    std::optional<WebExtensionTabIdentifier> tab;
    String bookmark;
    bool showDefaults { false };
};

// Whether the last page menu built is the overriding extension's items alone
// (menus.overrideContext without showDefaults).
static bool& extensionMenuHidesDefaultsFlagHaiku()
{
    static bool hides;
    return hides;
}

bool extensionMenuHidesDefaultsHaiku()
{
    return extensionMenuHidesDefaultsFlagHaiku();
}

static HashMap<WebPageProxyIdentifier, ExtensionMenuOverrideHaiku>& extensionMenuOverridesHaiku()
{
    static NeverDestroyed<HashMap<WebPageProxyIdentifier, ExtensionMenuOverrideHaiku>> overrides;
    return overrides;
}

static Vector<ExtensionMenuEntryHaiku> extensionMenuEntriesHaiku(WebExtensionContext& context, const WebExtensionMenuItem::MenuItemVector& items,
    const WebExtensionMenuItemContextParameters& parameters, Ref<JSON::Array>& shownIdentifiers)
{
    static uint64_t lastToken;
    Vector<ExtensionMenuEntryHaiku> entries;
    for (const auto& item : items) {
        if (!item->isVisible() || !item->matches(parameters))
            continue;
        // As the extension gave it: a string or an integer.
        if (auto decoded = decodeWebExtensionMenuIdentifier(item->identifier())) {
            if (auto* string = std::get_if<String>(&*decoded))
                shownIdentifiers->pushString(*string);
            else
                shownIdentifiers->pushDouble(static_cast<double>(std::get<int64_t>(*decoded)));
        }
        ExtensionMenuEntryHaiku entry;
        if (item->type() == WebExtensionMenuItemType::Separator) {
            entry.separator = true;
            entries.append(WTF::move(entry));
            continue;
        }
        // Chrome and Firefox show the selection in place of %s.
        entry.title = makeStringByReplacingAll(item->title(), "%s"_s, parameters.selectionString);
        entry.enabled = item->isEnabled();
        entry.checkable = isCheckedType(item->type());
        entry.checked = item->isChecked();
        entry.radio = item->type() == WebExtensionMenuItemType::Radio;
        // menus.create({icons}) (Firefox draws them; Chrome has none).
        if (RefPtr icon = item->icon({ 16, 16 })) {
            RefPtr buffer = WebCore::ImageBuffer::create({ 16, 16 }, WebCore::RenderingMode::Unaccelerated, WebCore::RenderingPurpose::DOM, 1,
                WebCore::ColorSpace::SRGB(), WebCore::PixelFormat::BGRA8);
            if (buffer) {
                icon->paint(buffer->context(), { 0, 0, 16, 16 });
                auto pixels = buffer->getPixelBuffer({ WebCore::AlphaPremultiplication::Unpremultiplied, WebCore::PixelFormat::BGRA8, WebCore::ColorSpace::SRGB() }, { 0, 0, 16, 16 });
                if (pixels && pixels->bytes().size() == 16 * 16 * 4)
                    entry.iconBGRA = Vector<uint8_t> { pixels->bytes() };
            }
        }
        if (!item->submenuItems().isEmpty())
            entry.children = extensionMenuEntriesHaiku(context, item->submenuItems(), parameters, shownIdentifiers);
        else {
            entry.token = ++lastToken;
            extensionMenuChoicesHaiku().emplace(entry.token, ExtensionMenuChoiceHaiku { &context, item, parameters });
        }
        entries.append(WTF::move(entry));
    }
    return entries;
}

// menus.onShown's info: what the menu was opened on (Firefox's OnShowData).
static String extensionMenuShownInfoHaiku(WebPageProxy& page, const WebExtensionMenuItemContextParameters& parameters, Ref<JSON::Array>&& menuIdentifiers)
{
    Ref info = JSON::Object::create();
    info->setArray("menuIds"_s, WTF::move(menuIdentifiers));
    Ref contexts = JSON::Array::create();
    contexts->pushString("all"_s);
    static constexpr std::array<std::pair<WebExtensionMenuItemContextType, ASCIILiteral>, 8> names { {
        { WebExtensionMenuItemContextType::Page, "page"_s }, { WebExtensionMenuItemContextType::Frame, "frame"_s },
        { WebExtensionMenuItemContextType::Selection, "selection"_s }, { WebExtensionMenuItemContextType::Link, "link"_s },
        { WebExtensionMenuItemContextType::Editable, "editable"_s }, { WebExtensionMenuItemContextType::Image, "image"_s },
        { WebExtensionMenuItemContextType::Video, "video"_s }, { WebExtensionMenuItemContextType::Audio, "audio"_s },
    } };
    for (auto& [type, name] : names) {
        if (parameters.types.contains(type))
            contexts->pushString(name);
    }
    info->setBoolean("editable"_s, parameters.editable);
    if (parameters.frameIdentifier)
        info->setDouble("frameId"_s, toWebAPI(*parameters.frameIdentifier));
    if (parameters.pageURL.isEmpty())
        info->setString("pageUrl"_s, page.pageLoadState().activeURL().string());
    if (!parameters.frameURL.isEmpty())
        info->setString("frameUrl"_s, parameters.frameURL.string());
    if (!parameters.linkURL.isEmpty()) {
        info->setString("linkUrl"_s, parameters.linkURL.string());
        info->setString("linkText"_s, parameters.linkText);
    }
    if (!parameters.sourceURL.isEmpty()) {
        info->setString("srcUrl"_s, parameters.sourceURL.string());
        info->setString("mediaType"_s, parameters.types.contains(WebExtensionMenuItemContextType::Image) ? "image"_s
            : parameters.types.contains(WebExtensionMenuItemContextType::Audio) ? "audio"_s : "video"_s);
    }
    if (!parameters.selectionString.isEmpty())
        info->setString("selectionText"_s, parameters.selectionString);
    static constexpr std::array<std::pair<WebExtensionMenuItemContextType, ASCIILiteral>, 5> browserNames { {
        { WebExtensionMenuItemContextType::Action, "action"_s }, { WebExtensionMenuItemContextType::PageAction, "page_action"_s },
        { WebExtensionMenuItemContextType::Tab, "tab"_s }, { WebExtensionMenuItemContextType::Bookmark, "bookmark"_s },
        { WebExtensionMenuItemContextType::ToolsMenu, "tools_menu"_s },
    } };
    for (auto& [type, name] : browserNames) {
        if (parameters.types.contains(type))
            contexts->pushString(name);
    }
    info->setArray("contexts"_s, WTF::move(contexts));
    if (!parameters.pageURL.isEmpty())
        info->setString("pageUrl"_s, parameters.pageURL.string());
    if (parameters.targetElementIdentifier)
        info->setDouble("targetElementId"_s, static_cast<double>(*parameters.targetElementIdentifier));
    if (!parameters.bookmarkIdentifier.isEmpty())
        info->setString("bookmarkId"_s, parameters.bookmarkIdentifier);
    if (!parameters.viewType.isEmpty())
        info->setString("viewType"_s, parameters.viewType);
    return info->toJSONString();
}

Vector<ExtensionMenuHaiku> extensionMenusForContextHaiku(WebPageProxy& page, const ContextMenuContextData& contextData, const FrameInfoData& fallbackFrame,
    Vector<WeakPtr<WebExtensionContext>>* shown)
{
    ASSERT(RunLoop::isMain());
    Vector<ExtensionMenuHaiku> menus;
    extensionMenuChoicesHaiku().clear();
    RefPtr controller = page.webExtensionController();
    if (!controller)
        return menus;
    const auto& hitTest = contextData.webHitTestResultData();
    const FrameInfoData& frame = hitTest && hitTest->frameInfo ? *hitTest->frameInfo : fallbackFrame;
    extensionMenuHidesDefaultsFlagHaiku() = false;
    // Without showDefaults, only the overriding extension's items.
    RefPtr<WebExtensionContext> onlyContext;
    // menus.overrideContext() on this page: that extension's items for its context only.
    if (auto menuOverride = extensionMenuOverridesHaiku().take(page.identifier()); menuOverride.context && menuOverride.context->isLoaded()) {
        extensionMenuHidesDefaultsFlagHaiku() = !menuOverride.showDefaults;
        if (!menuOverride.showDefaults)
            onlyContext = menuOverride.context.get();
        if (menuOverride.types.containsAny({ WebExtensionMenuItemContextType::Tab, WebExtensionMenuItemContextType::Bookmark })) {
            RefPtr overrideContext = menuOverride.context.get();
            RefPtr tab = menuOverride.tab ? overrideContext->getTab(*menuOverride.tab) : nullptr;
            RefPtr tabPage = tab ? tab->nativePage() : nullptr;
            return extensionMenusForBrowserHaiku(*controller, overrideContext->uniqueIdentifier(),
                menuOverride.types.contains(WebExtensionMenuItemContextType::Tab) ? "tab"_s : "bookmark"_s,
                tabPage ? std::optional { tabPage->identifier() } : std::nullopt, false, menuOverride.bookmark, shown);
        }
    }
    // The element the menu was opened on, for menus.getTargetElement() in
    // the page's content scripts (Firefox's targetElementId).
    static uint64_t lastTargetElement;
    std::optional<uint64_t> targetElement;
    if (hitTest) {
        targetElement = ++lastTargetElement;
        for (Ref context : controller->extensionContexts()) {
            if (context->isLoaded() && context->hasPermission(WebExtensionPermission::menus()))
                page.legacyMainFrameProcess().send(Messages::WebExtensionContextProxy::SetMenuTargetElementHaiku(page.webPageIDInMainFrameProcess(), *targetElement), context->identifier());
        }
    }
    for (Ref context : controller->extensionContexts()) {
        if (!context->isLoaded() || (onlyContext && context.ptr() != onlyContext.get())
            || !(context->hasPermission(WebExtensionPermission::menus()) || context->hasPermission(WebExtensionPermission::contextMenus())))
            continue;
        // A private window's page: only the extensions allowed in private browsing.
        if (page.websiteDataStore().sessionID().isEphemeral() && !context->hasAccessToPrivateData())
            continue;
        WebExtensionMenuItemContextParameters parameters;
        parameters.pageURL = page.pageLoadState().activeURL();
        parameters.targetElementIdentifier = targetElement;
        // Firefox's viewType: a tab's page, or the extension's popup or sidebar.
        if (context->getTab(page.identifier()))
            parameters.viewType = "tab"_s;
        else if (parameters.pageURL.protocol() == context->baseURL().protocol() && parameters.pageURL.host() == context->baseURL().host())
            parameters.viewType = context->isPopupPageHaiku(page) ? "popup"_s : "sidebar"_s;
        parameters.frameIdentifier = isMainFrameHaiku(frame, &page) ? WebExtensionFrameConstants::MainFrameIdentifier : toWebExtensionFrameIdentifier(std::optional { frame.frameID });
        parameters.frameURL = frame.request.url();
        RefPtr tab = context->getTab(page.identifier());
        if (tab)
            parameters.tabIdentifier = tab->identifier();
        if (!context->hasPermission(frame.request.url(), tab.get()) && (!tab || !isMainFrameHaiku(frame, &page) || !context->hasPermission(WebExtensionPermission::activeTab())))
            continue;
        if (hitTest) {
            if (!hitTest->absoluteImageURL.isEmpty()) {
                parameters.types.add(WebExtensionMenuItemContextType::Image);
                parameters.sourceURL = URL { hitTest->absoluteImageURL };
            }
            if (!hitTest->absoluteMediaURL.isEmpty() && hitTest->elementType != WebHitTestResultData::ElementType::None) {
                parameters.sourceURL = URL { hitTest->absoluteMediaURL };
                parameters.types.add(hitTest->elementType == WebHitTestResultData::ElementType::Audio
                    ? WebExtensionMenuItemContextType::Audio : WebExtensionMenuItemContextType::Video);
            }
            if (hitTest->isContentEditable) {
                parameters.types.add(WebExtensionMenuItemContextType::Editable);
                parameters.editable = true;
            }
            if (hitTest->isSelected && !contextData.selectedText().isEmpty()) {
                parameters.types.add(WebExtensionMenuItemContextType::Selection);
                parameters.selectionString = contextData.selectedText();
            }
            if (!hitTest->absoluteLinkURL.isEmpty()) {
                parameters.types.remove(WebExtensionMenuItemContextType::Selection);
                parameters.types.add(WebExtensionMenuItemContextType::Link);
                parameters.linkURL = URL { hitTest->absoluteLinkURL };
                parameters.linkText = hitTest->linkLabel;
            }
        }
        if (parameters.types.isEmpty())
            parameters.types.add(isMainFrameHaiku(frame, &page) ? WebExtensionMenuItemContextType::Page : WebExtensionMenuItemContextType::Frame);
        Ref shownIdentifiers = JSON::Array::create();
        auto entries = extensionMenuEntriesHaiku(context, context->mainMenuItems(), parameters, shownIdentifiers);
        if (!entries.isEmpty())
            menus.append({ context->uniqueIdentifier(), protect(context->extension())->displayShortName(), WTF::move(entries) });
        if (shown && context->hasPermission(WebExtensionPermission::menus())) {
            shown->append(context.get());
            context->fireMenusShownEventHaiku(extensionMenuShownInfoHaiku(page, parameters, WTF::move(shownIdentifiers)), tab ? std::optional { tab->parameters() } : std::nullopt);
        }
    }
    return menus;
}

void performExtensionMenuItemHaiku(uint64_t token)
{
    performExtensionMenuItemHaiku(token, { }, 0);
}

void performExtensionMenuItemHaiku(uint64_t token, Vector<String>&& modifiers, int32_t button)
{
    ASSERT(RunLoop::isMain());
    auto found = extensionMenuChoicesHaiku().find(token);
    if (found == extensionMenuChoicesHaiku().end())
        return;
    auto choice = std::move(found->second);
    extensionMenuChoicesHaiku().clear();
    choice.parameters.modifiers = WTF::move(modifiers);
    choice.parameters.button = button;
    if (RefPtr context = choice.context; context && context->isLoaded())
        context->performMenuItem(choice.item, choice.parameters, WebExtensionContext::UserTriggered::Yes);
}

// The browser's own menus: the toolbar button's, the tab strip's, a
// bookmark's and the Tools menu.
Vector<ExtensionMenuHaiku> extensionMenusForBrowserHaiku(WebExtensionController& controller, const String& extensionIdentifier, const String& menuContext,
    std::optional<WebPageProxyIdentifier> tabPage, bool pageAction, const String& bookmarkIdentifier, Vector<WeakPtr<WebExtensionContext>>* shown)
{
    ASSERT(RunLoop::isMain());
    Vector<ExtensionMenuHaiku> menus;
    extensionMenuChoicesHaiku().clear();
    using Type = WebExtensionMenuItemContextType;
    std::optional<Type> type;
    if (menuContext == "action"_s)
        type = pageAction ? Type::PageAction : Type::Action;
    else if (menuContext == "tab"_s)
        type = Type::Tab;
    else if (menuContext == "bookmark"_s)
        type = Type::Bookmark;
    else if (menuContext == "tools_menu"_s)
        type = Type::ToolsMenu;
    if (!type)
        return menus;
    for (Ref context : controller.extensionContexts()) {
        if (!context->isLoaded() || (!extensionIdentifier.isEmpty() && context->uniqueIdentifier() != extensionIdentifier)
            || !(context->hasPermission(WebExtensionPermission::menus()) || context->hasPermission(WebExtensionPermission::contextMenus())))
            continue;
        // A bookmark's items need the bookmarks permission (Firefox).
        if (*type == Type::Bookmark && !context->hasPermission("bookmarks"_s))
            continue;
        WebExtensionMenuItemContextParameters parameters;
        parameters.types.add(*type);
        RefPtr tab = tabPage ? context->getTab(*tabPage) : nullptr;
        if (!tab) {
            if (RefPtr window = context->frontmostWindow())
                tab = window->activeTab();
        }
        if (tab && tab->isOpen() && tab->extensionHasAccess()) {
            parameters.tabIdentifier = tab->identifier();
            // The page's address only where the extension may see it.
            if (context->hasPermission(tab->url(), tab.get()) || context->hasPermission("tabs"_s)) {
                parameters.pageURL = tab->url();
                parameters.frameURL = tab->url();
            }
        }
        if (*type == Type::Bookmark)
            parameters.bookmarkIdentifier = bookmarkIdentifier;
        Ref shownIdentifiers = JSON::Array::create();
        auto entries = extensionMenuEntriesHaiku(context, context->mainMenuItems(), parameters, shownIdentifiers);
        // Chrome's ACTION_MENU_TOP_LEVEL_LIMIT.
        if (*type == Type::Action || *type == Type::PageAction) {
            size_t counted = 0;
            entries.removeAllMatching([&](auto& entry) { return !entry.separator && ++counted > 6; });
        }
        if (!entries.isEmpty())
            menus.append({ context->uniqueIdentifier(), protect(context->extension())->displayShortName(), WTF::move(entries) });
        if (shown && context->hasPermission(WebExtensionPermission::menus())) {
            shown->append(context.get());
            Ref info = JSON::Object::create();
            info->setArray("menuIds"_s, WTF::move(shownIdentifiers));
            Ref contexts = JSON::Array::create();
            contexts->pushString(*type == Type::Action ? (protect(context->extension())->supportsManifestVersion(3) ? "action"_s : "browser_action"_s)
                : *type == Type::PageAction ? "page_action"_s : menuContext);
            info->setArray("contexts"_s, WTF::move(contexts));
            info->setBoolean("editable"_s, false);
            if (!parameters.pageURL.isEmpty())
                info->setString("pageUrl"_s, parameters.pageURL.string());
            if (!parameters.bookmarkIdentifier.isEmpty())
                info->setString("bookmarkId"_s, parameters.bookmarkIdentifier);
            context->fireMenusShownEventHaiku(info->toJSONString(), tab ? std::optional { tab->parameters() } : std::nullopt);
        }
    }
    return menus;
}

void setExtensionMenuOverrideHaiku(WebExtensionContext& context, WebPageProxyIdentifier page, const String& optionsJSON)
{
    ASSERT(RunLoop::isMain());
    RefPtr value = JSON::Value::parseJSON(optionsJSON);
    RefPtr options = value ? value->asObject() : nullptr;
    if (!options)
        return;
    ExtensionMenuOverrideHaiku menuOverride;
    menuOverride.context = context;
    auto menuContext = options->getString("context"_s);
    if (menuContext == "tab"_s) {
        menuOverride.types = WebExtensionMenuItemContextType::Tab;
        if (auto tabId = options->getDouble("tabId"_s))
            menuOverride.tab = toWebExtensionTabIdentifier(*tabId);
    } else if (menuContext == "bookmark"_s) {
        menuOverride.types = WebExtensionMenuItemContextType::Bookmark;
        menuOverride.bookmark = options->getString("bookmarkId"_s);
    }
    // Firefox's showDefaults (false unless given): without it the menu is
    // this extension's items alone, the browser's and other extensions' too
    // left out; with no context, its items for the page.
    menuOverride.showDefaults = options->getBoolean("showDefaults"_s).value_or(false);
    extensionMenuOverridesHaiku().set(page, WTF::move(menuOverride));
}

void fireExtensionMenusHiddenHaiku(Vector<WeakPtr<WebExtensionContext>>&& shown)
{
    ASSERT(RunLoop::isMain());
    for (auto& weakContext : shown) {
        if (RefPtr context = weakContext.get(); context && context->isLoaded())
            context->fireMenusHiddenEventHaiku();
    }
}

} // namespace WebKit

#endif
