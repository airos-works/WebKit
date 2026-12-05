/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#include "config.h"
#include "ExtensionWebViewWPE.h"

#if USE(SUMMIT_EXTENSIONS) && !PLATFORM(HAIKU)

#include "ContextMenuContextData.h"
#include "ExtensionActionPopupWPE.h"
#include "FrameInfoData.h"
#include "NativeBrowserCommandWPE.h"
#include "WPEWebViewPlatform.h"
#include "WebExtensionContext.h"
#include "haiku/WebExtensionContextMenusHaiku.h"
#include <wtf/JSONValues.h>
#include <wtf/NeverDestroyed.h>
#include "wpe/headless/WPEDisplayHeadless.h"
#include <wtf/glib/GRefPtr.h>

namespace WebKit {

// One headless display for every extension page of the process.
static WPEDisplay* extensionDisplay()
{
    static GRefPtr<WPEDisplay> display = adoptGRef(wpe_display_headless_new());
    return display.get();
}

WebView::WebView(Ref<API::PageConfiguration>&& configuration)
    : m_view(WKWPE::ViewPlatform::create(extensionDisplay(), configuration.get()))
{
}

WebView::~WebView()
{
    close();
}

Ref<WebView> WebView::createForExtensionBackground(Ref<API::PageConfiguration>&& configuration)
{
    return adoptRef(*new WebView(WTF::move(configuration)));
}

Ref<WebView> WebView::createForExtensionPopup(std::shared_ptr<WebViewStateHaiku>, Ref<API::PageConfiguration>&& configuration, Function<void(const URL&)>&&)
{
    return adoptRef(*new WebView(WTF::move(configuration)));
}

Ref<WebView> WebView::createForExtensionPage(std::shared_ptr<WebViewStateHaiku>, Ref<API::PageConfiguration>&& configuration)
{
    return adoptRef(*new WebView(WTF::move(configuration)));
}

WebPageProxy* WebView::page() const
{
    return m_view ? &m_view->page() : nullptr;
}

void WebView::close()
{
    if (m_closed || !m_view)
        return;
    m_closed = true;
    m_view->page().close();
}

#if ENABLE(WK_WEB_EXTENSIONS) && ENABLE(CONTEXT_MENUS)
// The open context menu, for menus.refresh and menus.onHidden: what it was
// made for, the extensions told of it (menus.onShown) and its items.
struct ShownExtensionMenuWPE {
    WeakPtr<WebPageProxy> page;
    ContextMenuContextData context;
    FrameInfoData frame;
    Vector<WeakPtr<WebExtensionContext>> shown;
    String itemsJSON;
};

static std::optional<ShownExtensionMenuWPE>& shownExtensionMenuWPE()
{
    static NeverDestroyed<std::optional<ShownExtensionMenuWPE>> menu;
    return menu.get();
}

static Ref<JSON::Array> extensionMenuEntriesJSON(const Vector<ExtensionMenuEntryHaiku>& entries)
{
    Ref array = JSON::Array::create();
    for (auto& entry : entries) {
        Ref item = JSON::Object::create();
        if (entry.separator)
            item->setBoolean("separator"_s, true);
        else {
            item->setString("title"_s, entry.title);
            item->setBoolean("enabled"_s, entry.enabled);
            item->setBoolean("checkable"_s, entry.checkable);
            item->setBoolean("checked"_s, entry.checked);
            if (!entry.children.isEmpty())
                item->setArray("items"_s, extensionMenuEntriesJSON(entry.children));
            else
                item->setDouble("token"_s, static_cast<double>(entry.token));
        }
        array->pushObject(WTF::move(item));
    }
    return array;
}

// [{"name": <extension>, "items": [{"title", "enabled", "checkable",
// "checked", "token" or "items"} or {"separator": true}]}]
static String extensionMenusJSON(const Vector<ExtensionMenuHaiku>& menus)
{
    Ref array = JSON::Array::create();
    for (auto& menu : menus) {
        Ref object = JSON::Object::create();
        object->setString("name"_s, menu.extensionName);
        object->setArray("items"_s, extensionMenuEntriesJSON(menu.entries));
        array->pushObject(WTF::move(object));
    }
    return array->toJSONString();
}

void extensionContextMenuShownWPE(WebPageProxy& page, const ContextMenuContextData& context, const FrameInfoData& frame)
{
    // A menu replaces the last one, which closed first.
    extensionContextMenuClosedWPE();
    ShownExtensionMenuWPE shown { page, context, frame, { }, { } };
    shown.itemsJSON = extensionMenusJSON(extensionMenusForContextHaiku(page, context, frame, &shown.shown));
    shownExtensionMenuWPE() = WTF::move(shown);
}

String extensionContextMenuItemsWPE()
{
    auto& menu = shownExtensionMenuWPE();
    return menu ? menu->itemsJSON : "[]"_s;
}

void extensionContextMenuClosedWPE()
{
    auto& menu = shownExtensionMenuWPE();
    if (!menu)
        return;
    auto shown = WTF::move(menu->shown);
    menu.reset();
    fireExtensionMenusHiddenHaiku(WTF::move(shown));
}

void refreshExtensionMenusHaiku(WebExtensionContext& context)
{
    auto& menu = shownExtensionMenuWPE();
    if (!menu || !menu->shown.containsIf([&](auto& item) { return item.get() == &context; }))
        return;
    RefPtr page = menu->page.get();
    if (!page || page->isClosed())
        return;
    menu->itemsJSON = extensionMenusJSON(extensionMenusForContextHaiku(*page, menu->context, menu->frame));
    NativeBrowserCommand message(summitContextMenuRefreshWPE);
    if (message.AddString("items", menu->itemsJSON) == B_OK)
        NativeBrowserTarget { 2 }.SendMessage(&message); // The action listener (ExtensionActionPopupWPE.cpp).
}
#else
void refreshExtensionMenusHaiku(WebExtensionContext&)
{
}
void extensionContextMenuShownWPE(WebPageProxy&, const ContextMenuContextData&, const FrameInfoData&)
{
}
String extensionContextMenuItemsWPE()
{
    return "[]"_s;
}
void extensionContextMenuClosedWPE()
{
}
#endif

} // namespace WebKit

#endif
