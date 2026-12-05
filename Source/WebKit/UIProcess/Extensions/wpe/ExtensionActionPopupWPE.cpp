/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#include "config.h"
#include "ExtensionActionPopupWPE.h"
#include "SummitHaikuTypes.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS) && !PLATFORM(HAIKU)

#include "WebExtensionAction.h"
#include "WebExtensionContext.h"
#include "WebExtensionContextProxyMessages.h"
#include "WebExtensionPermission.h"
#include "WebExtensionController.h"
#include "WebExtensionTab.h"
#include "WebExtensionUtilities.h"
#include "WebExtensionWindow.h"
#include "WebPageProxy.h"
#include "WebKitBrowserCommandCodes.h"

namespace WebKit {

// The action popup's part of WebExtensionContext on WPE; Haiku's is in
// haiku/ExtensionActionPopupHaiku.cpp. The app shows the popup (see
// ExtensionActionPopupWPE.h).

static constexpr uint64_t actionListenerTargetWPE = 2;

Ref<ExtensionActionPopupHaiku> ExtensionActionPopupHaiku::create(WebExtensionContext& context, WebExtensionAction& action, WebExtensionTab& tab)
{
    return adoptRef(*new ExtensionActionPopupHaiku(context, action, tab));
}

ExtensionActionPopupHaiku::ExtensionActionPopupHaiku(WebExtensionContext& context, WebExtensionAction& action, WebExtensionTab& tab)
    : m_context(context)
    , m_action(action)
    , m_tab(tab)
    , m_url(URL { context.baseURL(), action.popupPath() })
{
}

ExtensionActionPopupHaiku::~ExtensionActionPopupHaiku() = default;

bool ExtensionActionPopupHaiku::start()
{
    RefPtr context = m_context.get();
    RefPtr tabPage = m_tab->nativePage();
    if (!context || !tabPage)
        return false;
    NativeBrowserCommand message(summitPopupShowWPE);
    return message.AddString("extension_identifier", context->uniqueIdentifier()) == B_OK
        && message.AddString("url", m_url.string()) == B_OK
        && message.AddString("title", m_action->label()) == B_OK
        && message.AddString("page_identifier", String::number(tabPage->identifier().toUInt64())) == B_OK
        && NativeBrowserTarget { actionListenerTargetWPE }.SendMessage(&message) == B_OK;
}

bool ExtensionActionPopupHaiku::attach(WebExtensionContext& context, WebPageProxy& page)
{
    RefPtr popup = context.m_nativeActionPopup;
    if (!popup || popup->m_closed || popup->m_page)
        return false;
    popup->m_page = &page;
    context.addPopupPage(page, popup->m_action);
    return true;
}

void ExtensionActionPopupHaiku::detach()
{
    m_closed = true;
    RefPtr context = m_context.get();
    if (RefPtr page = std::exchange(m_page, nullptr); page && context)
        context->m_popupPageActionMap.remove(*page);
    if (context && context->m_nativeActionPopup == this)
        context->m_nativeActionPopup = nullptr;
}

void ExtensionActionPopupHaiku::closedByEmbedder(WebExtensionContext& context)
{
    if (RefPtr popup = context.m_nativeActionPopup)
        popup->detach();
}

void ExtensionActionPopupHaiku::close()
{
    if (m_closed)
        return;
    Ref protectedThis { *this };
    detach();
    if (RefPtr context = m_context.get()) {
        NativeBrowserCommand message(summitPopupCloseWPE);
        if (message.AddString("extension_identifier", context->uniqueIdentifier()) == B_OK)
            NativeBrowserTarget { actionListenerTargetWPE }.SendMessage(&message);
    }
}

void WebExtensionContext::notificationsEmbedderHaiku(const String& operation, const String& identifier, const String& optionsJSON)
{
    if (!isLoaded() || identifier.isEmpty() || (operation != "present"_s && operation != "clear"_s)
        || !hasPermission(WebExtensionPermission::notifications()))
        return;
    NativeBrowserCommand message(summitNotificationWPE);
    if (message.AddString("extension_identifier", uniqueIdentifier()) == B_OK
        && message.AddString("extension_name", protect(extension())->displayName()) == B_OK
        && message.AddString("operation", operation) == B_OK
        && message.AddString("notification", identifier) == B_OK
        && message.AddString("options", optionsJSON) == B_OK)
        NativeBrowserTarget { actionListenerTargetWPE }.SendMessage(&message);
}

bool ExtensionActionPopupHaiku::isForTab(const WebExtensionTab& tab) const
{
    return m_tab.ptr() == &tab;
}

void WebExtensionContext::actionOpenPopup(WebPageProxyIdentifier, std::optional<WebExtensionWindowIdentifier> windowIdentifier,
    std::optional<WebExtensionTabIdentifier> tabIdentifier, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completion)
{
    ASSERT(RunLoop::isMain());
    constexpr auto api = "action.openPopup()"_s;
    auto reject = [&](const String& message) { completion(toWebExtensionError(api, nullString(), message)); };
    if ((windowIdentifier && tabIdentifier)
        || (windowIdentifier && (!isValid(windowIdentifier) || (!isCurrent(windowIdentifier) && windowIdentifier->toUInt64() > 9007199254740991ULL)))
        || (tabIdentifier && (!isValid(tabIdentifier) || tabIdentifier->toUInt64() > 9007199254740991ULL))) {
        reject("Invalid popup target."_s);
        return;
    }
    RefPtr controller = extensionController();
    if (!isLoaded() || !controller) {
        reject("The extension is no longer loaded."_s);
        return;
    }
    RefPtr<WebExtensionTab> tab;
    RefPtr<WebExtensionWindow> window;
    if (tabIdentifier) {
        tab = getTab(*tabIdentifier);
        window = tab ? tab->window() : nullptr;
    } else {
        window = windowIdentifier && !isCurrent(windowIdentifier) ? getWindow(*windowIdentifier) : focusedWindow();
        tab = window ? window->activeTab() : nullptr;
    }
    if (!window || !window->isOpen() || !window->extensionHasAccess() || !window->isFocused()) {
        reject("The target browser window is not focused or accessible."_s);
        return;
    }
    if (!tab || !isValidTab(*tab) || !tab->isOpen() || !tab->extensionHasAccess() || window->activeTab().get() != tab.get()) {
        reject("The popup target is not the active tab."_s);
        return;
    }
    for (auto& context : controller->extensionContexts()) {
        if (context->m_nativeActionPopup) {
            reject("Another extension popup is already open."_s);
            return;
        }
    }
    Ref action = getOrCreateAction(tab.get());
    if (!action->isEnabled() || !action->presentsPopup()) {
        reject("The action is disabled or has no popup."_s);
        return;
    }
    // Programmatic presentation neither grants activeTab nor fires onClicked.
    // The popup counts as presented once the app was asked to show it.
    Ref popup = ExtensionActionPopupHaiku::create(*this, action, *tab);
    m_nativeActionPopup = popup.copyRef();
    if (!popup->start()) {
        closeNativeActionPopup();
        reject("The popup could not be shown."_s);
        return;
    }
    completion({ });
}

void WebExtensionContext::closeNativeActionPopup()
{
    if (RefPtr popup = m_nativeActionPopup)
        popup->close();
}

void WebExtensionContext::closeNativeActionPopupForTab(WebExtensionTab& tab)
{
    if (m_nativeActionPopup && m_nativeActionPopup->isForTab(tab))
        closeNativeActionPopup();
}

void WebExtensionContext::validateNativeActionPopup()
{
}

void WebExtensionContext::performAction(WebExtensionTab* tab, UserTriggered userTriggered)
{
    ASSERT(RunLoop::isMain());
    Ref protectedThis { *this };
    if (!isLoaded() || !(extension().hasAction() || extension().hasBrowserAction() || extension().hasPageAction()))
        return;
    RefPtr target = tab;
    if (!target) {
        if (RefPtr window = frontmostWindow(IgnoreExtensionAccess::Yes))
            target = window->activeTab();
    }
    if (!target || !isValidTab(*target) || !target->isOpen() || !target->extensionHasAccess())
        return;
    Ref action = getOrCreateAction(target.get());
    if (!action->isEnabled())
        return;
    if (userTriggered == UserTriggered::Yes)
        userGesturePerformed(*target);
    if (!action->presentsPopup()) {
        fireActionClickedEventIfNeeded(target.get());
        return;
    }
    closeNativeActionPopup();
    Ref popup = ExtensionActionPopupHaiku::create(*this, action, *target);
    m_nativeActionPopup = popup.copyRef();
    if (!popup->start())
        closeNativeActionPopup();
}

// The page action's button: its popup, or pageAction.onClicked with OnClickData.
void WebExtensionContext::performPageActionHaiku(WebExtensionTab& tab, const String& clickDataJSON)
{
    ASSERT(RunLoop::isMain());
    Ref protectedThis { *this };
    Ref protectedTab { tab };
    if (!isLoaded() || !hasPageActionHaiku() || !isValidTab(tab) || !tab.isOpen() || !tab.extensionHasAccess())
        return;
    Ref action = getOrCreatePageAction(&tab);
    if (!action->isEnabled())
        return;
    userGesturePerformed(tab);
    closeNativeActionPopup();
    if (action->presentsPopup()) {
        Ref popup = ExtensionActionPopupHaiku::create(*this, action, tab);
        m_nativeActionPopup = popup.copyRef();
        if (!popup->start())
            closeNativeActionPopup();
        return;
    }
    auto loadIdentifier = privilegedIdentifier();
    constexpr auto type = WebExtensionEventListenerType::PageActionOnClickedHaiku;
    wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [this, protectedThis = Ref { *this }, tab = Ref { tab }, loadIdentifier, clickDataJSON] {
        if (!isLoaded() || !m_privilegedIdentifier || *m_privilegedIdentifier != loadIdentifier || !isValidTab(tab) || !tab->isOpen() || !tab->extensionHasAccess())
            return;
        sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchActionClickedEventHaiku(true, tab->parameters(), clickDataJSON));
    });
}

} // namespace WebKit

#endif
