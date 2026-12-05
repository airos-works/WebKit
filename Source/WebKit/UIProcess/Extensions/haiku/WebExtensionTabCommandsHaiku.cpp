/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "WebExtensionTab.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "BrowserTabRegistryHaiku.h"
#include "WebExtensionController.h"
#include "WebExtensionContext.h"
#include "WebExtensionUtilities.h"
#include "WebExtensionWindow.h"
#include "WebKitContext.h"
#include "WebPageProxy.h"
#if PLATFORM(HAIKU)
#include "WebViewPrivate.h"
#endif
#include "SummitHaikuTypes.h"
#include <WebCore/MediaProducer.h>

// The native browser owns its tabs and windows. Every change below is a request
// to that host through the context's browser-command bridge; the read-only
// state in WebExtensionTabHaiku.cpp and WebExtensionWindowHaiku.cpp follows
// once the host resubmits its window through BWebKitContext::SetBrowserWindowTabs.

namespace WebKit {

using VoidCompletion = CompletionHandler<void(std::expected<void, WebExtensionError>&&)>;

static void failAsynchronously(VoidCompletion&& completion, const String& apiName, ASCIILiteral reason)
{
    RunLoop::mainSingleton().dispatch([completion = WTF::move(completion), error = toErrorString(apiName, nullString(), reason).isolatedCopy()]() mutable {
        completion(makeUnexpected(WTF::move(error)));
    });
}

static void sendTabCommand(const WebExtensionTab& tab, uint32_t command, const String& apiName, Function<bool(BMessage&)>&& addFields, VoidCompletion&& completion)
{
    RefPtr context = tab.extensionContext();
    BMessage message(B_WEBKIT_BROWSER_COMMAND);
    if (!context || !tab.isOpen() || !tab.extensionHasAccess()) {
        failAsynchronously(WTF::move(completion), apiName, "tab not found"_s);
        return;
    }
    bool complete = message.AddUInt32("command", command) == B_OK && context->addNativeBrowserCommandTab(message, tab);
    if (RefPtr window = complete ? tab.window() : nullptr)
        complete = context->addNativeBrowserCommandWindow(message, *window);
    if (complete && addFields)
        complete = addFields(message);
    if (!complete) {
        failAsynchronously(WTF::move(completion), apiName, "the tab is not available in the browser"_s);
        return;
    }
    context->sendNativeBrowserCommand(WTF::move(message), apiName, [completion = WTF::move(completion)](WebExtensionContext::NativeBrowserCommandResult&& result) mutable {
        if (!result) {
            completion(makeUnexpected(result.error()));
            return;
        }
        completion({ });
    });
}

RefPtr<WebExtensionTab> WebExtensionTab::parentTab() const
{
    // The page that opened this one, or the tab an extension named
    // (tabs.create() or tabs.update() with openerTabId).
    RefPtr context = m_extensionContext.get();
    RefPtr controller = context ? context->extensionController() : nullptr;
    RefPtr page = nativePage();
    auto opener = controller && page ? controller->openerPageHaiku(page->identifier()) : std::nullopt;
    return opener ? context->getTab(*opener) : nullptr;
}

void WebExtensionTab::setParentTab(RefPtr<WebExtensionTab> parent, VoidCompletion&& completion)
{
    // Tree Style Tab and Sidebery set it to build their trees. As in Chrome,
    // the opener is a tab of the same window.
    RefPtr context = m_extensionContext.get();
    RefPtr controller = context ? context->extensionController() : nullptr;
    RefPtr page = nativePage();
    RefPtr parentPage = parent ? parent->nativePage() : nullptr;
    if (!controller || !page || !parentPage) {
        failAsynchronously(WTF::move(completion), "tabs.update()"_s, "tab not found"_s);
        return;
    }
    if (parent->window() != window()) {
        failAsynchronously(WTF::move(completion), "tabs.update()"_s, "the opener must be in the same window"_s);
        return;
    }
    controller->setOpenerPageHaiku(page->identifier(), parentPage->identifier());
    completion({ });
}

void WebExtensionTab::setReaderModeActive(bool active, VoidCompletion&& completion)
{
    if (active == isReaderModeActive()) {
        completion({ });
        return;
    }
    if (active && !isReaderModeAvailable()) {
        failAsynchronously(WTF::move(completion), "tabs.toggleReaderMode()"_s, "the tab's page has no article for Reader view"_s);
        return;
    }
    sendTabCommand(*this, B_WEBKIT_BROWSER_SET_READER, "tabs.toggleReaderMode()"_s, [active](BMessage& message) {
        return message.AddBool("active", active) == B_OK;
    }, WTF::move(completion));
}

bool WebExtensionTab::isPinned() const
{
    // The browser reports its pinned tabs (BWebKitContext::SetBrowserTabPinned).
    RefPtr page = nativePage();
    RefPtr context = m_extensionContext.get();
    RefPtr controller = context ? context->extensionController() : nullptr;
    return page && isValid() && controller && controller->nativeBrowserTabs()->isPinned(page->identifier());
}

void WebExtensionTab::setPinned(bool pinned, VoidCompletion&& completion)
{
    sendTabCommand(*this, B_WEBKIT_BROWSER_SET_PINNED, "tabs.update()"_s, [pinned](BMessage& message) {
        return message.AddBool("pinned", pinned) == B_OK;
    }, WTF::move(completion));
}

bool WebExtensionTab::isPlayingAudio() const
{
    RefPtr page = nativePage();
    return page && isValid() && page->isPlayingAudio();
}

bool WebExtensionTab::isMuted() const
{
    RefPtr page = nativePage();
    return page && isValid() && page->isAudioMuted();
}

void WebExtensionTab::setMuted(bool muted, VoidCompletion&& completion)
{
    RefPtr page = nativePage();
    if (!page || !isOpen() || !extensionHasAccess()) {
        failAsynchronously(WTF::move(completion), "tabs.update()"_s, "tab not found"_s);
        return;
    }
    // Audio muting is page state without a native browser control, so the
    // engine applies it directly. Capture devices keep their current state.
    auto state = page->mutedStateFlags();
    if (muted)
        state.add(WebCore::MediaProducerMutedState::AudioIsMuted);
    else
        state.remove(WebCore::MediaProducerMutedState::AudioIsMuted);
    page->setMuted(state);
#if PLATFORM(HAIKU)
    // The browser's tab strip and tab menu show it too.
    if (auto* client = static_cast<WebView*>(page->pageClient()); client && client->page() == page.get())
        client->notifyState();
#endif
    RefPtr context = m_extensionContext.get();
    // MutedInfo.reason "extension" with its id; the change is reported here,
    // not again by the view (WebView::notifyState).
    if (RefPtr controller = context ? context->extensionController() : nullptr) {
        auto& extras = controller->nativeBrowserTabs()->extras(page->identifier());
        extras.reportedMuted = page->isAudioMuted();
        extras.mutedReason = "extension"_s;
        extras.mutedExtension = context->uniqueIdentifier();
    }
    if (context) {
        for (Ref other : context->extensionController()->extensionContexts()) {
            if (RefPtr tab = other->getTab(page->identifier()))
                other->didChangeTabProperties(*tab, { ChangedProperties::Muted });
        }
    }
    completion({ });
}

void WebExtensionTab::activate(VoidCompletion&& completion)
{
    sendTabCommand(*this, B_WEBKIT_BROWSER_ACTIVATE_TAB, "tabs.update()"_s, nullptr, WTF::move(completion));
}

void WebExtensionTab::moveToIndex(int32_t index, WebExtensionWindow* into, VoidCompletion&& completion)
{
    // Another window: the host moves the tab's page view there.
    std::optional<BMessenger> target;
    if (RefPtr window = this->window(); into && into != window.get()) {
        RefPtr context = extensionContext();
        RefPtr controller = context ? context->extensionController() : nullptr;
        auto state = controller && into->isValid() ? controller->nativeBrowserTabs()->window(into->nativeWindowIdentifier()) : std::nullopt;
        if (!state || !state->messenger.IsValid()) {
            failAsynchronously(WTF::move(completion), "tabs.move()"_s, "window not found"_s);
            return;
        }
        target = state->messenger;
    }
    sendTabCommand(*this, B_WEBKIT_BROWSER_MOVE_TAB, "tabs.move()"_s, [index, target](BMessage& message) {
        return message.AddInt32("index", index) == B_OK && (!target || message.AddMessenger("target_window", *target) == B_OK);
    }, WTF::move(completion));
}

void WebExtensionTab::setSelected(bool selected, VoidCompletion&& completion)
{
    // The native tab strip has a single selection, which is its active tab.
    if (selected == isSelected()) {
        completion({ });
        return;
    }
    if (!selected) {
        // Only the active tab is ever selected, and as in Chrome the active
        // tab stays highlighted: nothing to remove from the selection.
        completion({ });
        return;
    }
    activate(WTF::move(completion));
}

void WebExtensionTab::loadURL(const URL& url, VoidCompletion&& completion)
{
    sendTabCommand(*this, B_WEBKIT_BROWSER_NAVIGATE_TAB, "tabs.update()"_s, [url](BMessage& message) {
        return message.AddString("url", makeUTF8CString(url.string()).legacyCStringPointer()) == B_OK;
    }, WTF::move(completion));
}

void WebExtensionTab::reload(ReloadFromOrigin fromOrigin, VoidCompletion&& completion)
{
    sendTabCommand(*this, B_WEBKIT_BROWSER_RELOAD_TAB, "tabs.reload()"_s, [fromOrigin](BMessage& message) {
        return message.AddBool("bypass_cache", fromOrigin == ReloadFromOrigin::Yes) == B_OK;
    }, WTF::move(completion));
}

double WebExtensionTab::zoomFactor() const
{
    RefPtr page = nativePage();
    return page && isValid() ? page->pageZoomFactor() : 1;
}

void WebExtensionTab::setZoomFactor(double zoomFactor, VoidCompletion&& completion)
{
    sendTabCommand(*this, B_WEBKIT_BROWSER_SET_ZOOM, "tabs.setZoom()"_s, [zoomFactor](BMessage& message) {
        return message.AddDouble("zoom", zoomFactor) == B_OK;
    }, WTF::move(completion));
}

void WebExtensionTab::goBack(VoidCompletion&& completion)
{
    sendTabCommand(*this, B_WEBKIT_BROWSER_GO_BACK, "tabs.goBack()"_s, nullptr, WTF::move(completion));
}

void WebExtensionTab::goForward(VoidCompletion&& completion)
{
    sendTabCommand(*this, B_WEBKIT_BROWSER_GO_FORWARD, "tabs.goForward()"_s, nullptr, WTF::move(completion));
}

void WebExtensionTab::close(VoidCompletion&& completion)
{
    // The command names one tab here; tabs.remove() batches its own request.
    RefPtr context = extensionContext();
    BMessage message(B_WEBKIT_BROWSER_COMMAND);
    static constexpr auto apiName = "tabs.remove()"_s;
    if (!context || !isOpen() || !extensionHasAccess()) {
        failAsynchronously(WTF::move(completion), apiName, "tab not found"_s);
        return;
    }
    RefPtr window = this->window();
    if (message.AddUInt32("command", B_WEBKIT_BROWSER_CLOSE_TABS) != B_OK || !context->addNativeBrowserCommandTab(message, *this)
        || !window || !context->addNativeBrowserCommandWindow(message, *window)) {
        failAsynchronously(WTF::move(completion), apiName, "the tab is not available in the browser"_s);
        return;
    }
    context->sendNativeBrowserCommand(WTF::move(message), apiName, [completion = WTF::move(completion)](WebExtensionContext::NativeBrowserCommandResult&& result) mutable {
        if (!result) {
            completion(makeUnexpected(result.error()));
            return;
        }
        completion({ });
    });
}

static void sendWindowCommand(const WebExtensionWindow& window, uint32_t command, const String& apiName, Function<bool(BMessage&)>&& addFields, VoidCompletion&& completion)
{
    RefPtr context = window.extensionContext();
    BMessage message(B_WEBKIT_BROWSER_COMMAND);
    if (!context || !window.isOpen() || !window.extensionHasAccess()) {
        failAsynchronously(WTF::move(completion), apiName, "window not found"_s);
        return;
    }
    bool complete = message.AddUInt32("command", command) == B_OK && context->addNativeBrowserCommandWindow(message, window);
    if (complete && addFields)
        complete = addFields(message);
    if (!complete) {
        failAsynchronously(WTF::move(completion), apiName, "the window is not available in the browser"_s);
        return;
    }
    context->sendNativeBrowserCommand(WTF::move(message), apiName, [completion = WTF::move(completion)](WebExtensionContext::NativeBrowserCommandResult&& result) mutable {
        if (!result) {
            completion(makeUnexpected(result.error()));
            return;
        }
        completion({ });
    });
}

void WebExtensionWindow::setState(State state, VoidCompletion&& completion)
{
    sendWindowCommand(*this, B_WEBKIT_BROWSER_SET_WINDOW_STATE, "windows.update()"_s, [state](BMessage& message) {
        const char* name = "normal";
        switch (state) {
        case State::Normal:
            break;
        case State::Minimized:
            name = "minimized";
            break;
        case State::Maximized:
            name = "maximized";
            break;
        case State::Fullscreen:
            name = "fullscreen";
            break;
        }
        return message.AddString("state", name) == B_OK;
    }, WTF::move(completion));
}

void WebExtensionWindow::setFrameHaiku(WebCore::DoubleRect frame, VoidCompletion&& completion)
{
    sendWindowCommand(*this, B_WEBKIT_BROWSER_SET_WINDOW_FRAME, "windows.update()"_s, [frame](BMessage& message) {
        return message.AddDouble("left", frame.location().x()) == B_OK && message.AddDouble("top", frame.location().y()) == B_OK
            && message.AddDouble("width", frame.size().width()) == B_OK && message.AddDouble("height", frame.size().height()) == B_OK;
    }, WTF::move(completion));
}

void WebExtensionWindow::focus(VoidCompletion&& completion)
{
    sendWindowCommand(*this, B_WEBKIT_BROWSER_FOCUS_WINDOW, "windows.update()"_s, nullptr, WTF::move(completion));
}

void WebExtensionWindow::close(VoidCompletion&& completion)
{
    sendWindowCommand(*this, B_WEBKIT_BROWSER_CLOSE_WINDOW, "windows.remove()"_s, nullptr, WTF::move(completion));
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
