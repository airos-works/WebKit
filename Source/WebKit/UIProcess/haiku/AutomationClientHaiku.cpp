/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "AutomationClientHaiku.h"

#if ENABLE(REMOTE_INSPECTOR)

#include "APIAutomationSessionClient.h"
#include "BrowserCommandBrokerHaiku.h"
#include "BrowserTabRegistryHaiku.h"
#include "WebAutomationSession.h"
#include "WebKitContext.h"
#include "WebPageProxy.h"
#include "WebProcessPool.h"
#include "WebProcessProxy.h"
#include "WebViewPrivate.h"
#include <Message.h>
#include <limits>
#include <wtf/RunLoop.h>

namespace WebKit {

// The broker's owner of automation requests; extensions use their load's.
static constexpr uint64_t automationCommandOwnerHaiku = std::numeric_limits<uint64_t>::max();

static bool s_acceptInsecureCertsHaiku;

bool automationAcceptsInsecureCertsHaiku()
{
    ASSERT(isMainRunLoop());
    return s_acceptInsecureCertsHaiku;
}

// When the session ends its pages are ordinary tabs again.
static void releasePagesFromAutomationHaiku(WebProcessPool& processPool)
{
    for (auto& process : processPool.processes()) {
        for (auto& page : process->pages()) {
            if (!page->isControlledByAutomation())
                continue;
            page->setControlledByAutomation(false);
            markPageAutomatedHaiku(page.get(), false);
        }
    }
}

static BMessenger nativeViewOfPageHaiku(WebPageProxy& page)
{
    // Pages of the host's tabs always have a native BWebKitView bridge.
    auto* client = static_cast<WebView*>(page.pageClient());
    if (!client || client->page() != &page)
        return { };
    return client->nativeView();
}

class AutomationSessionClientHaiku final : public API::AutomationSessionClient {
public:
    AutomationSessionClientHaiku(const String& sessionIdentifier, std::weak_ptr<BrowserCommandBrokerHaiku> commands, std::weak_ptr<BrowserTabRegistryHaiku> tabs)
        : m_sessionIdentifier(sessionIdentifier)
        , m_commands(WTF::move(commands))
        , m_tabs(WTF::move(tabs))
    {
    }

    String sessionIdentifier() const override { return m_sessionIdentifier; }

    // A new window for the session's first browsing context (and whenever
    // the driver asks for a window); a tab of the session's window when it
    // prefers one. The host marks both as automated.
    void requestNewPageWithOptions(WebAutomationSession& session, API::AutomationSessionBrowsingContextOptions options, CompletionHandler<void(WebPageProxy*)>&& completionHandler) override
    {
        auto window = (options & API::AutomationSessionBrowsingContextOptionsPreferNewTab) ? automationWindow(session) : std::nullopt;
        BMessage message(B_WEBKIT_BROWSER_COMMAND);
        bool complete = message.AddUInt32("command", window ? B_WEBKIT_BROWSER_OPEN_TAB : B_WEBKIT_BROWSER_OPEN_WINDOW) == B_OK
            && message.AddString("url", "about:blank") == B_OK
            && message.AddBool("automation", true) == B_OK;
        if (complete && window) {
            complete = message.AddBool("active", true) == B_OK
                && message.AddInt32("index", -1) == B_OK
                && message.AddMessenger("window", window->messenger) == B_OK
                && message.AddUInt64("window_identifier", window->identifier) == B_OK;
        } else if (complete)
            complete = message.AddBool("focused", true) == B_OK && message.AddString("type", "normal") == B_OK;
        if (!complete) {
            completionHandler(nullptr);
            return;
        }
        send(WTF::move(message), [completionHandler = WTF::move(completionHandler)](BrowserCommandBrokerHaiku::Result&& result) mutable {
            RefPtr page = result.status == B_OK && !result.createdPages.isEmpty() ? WebProcessProxy::webPage(result.createdPages.first()) : nullptr;
            if (!page) {
                completionHandler(nullptr);
                return;
            }
            page->setControlledByAutomation(true);
            markPageAutomatedHaiku(*page, true);
            completionHandler(page.get());
        });
    }

    void requestSwitchToPage(WebAutomationSession&, WebPageProxy& page, CompletionHandler<void()>&& completionHandler) override
    {
        auto window = windowOfPage(page);
        auto view = nativeViewOfPageHaiku(page);
        if (!window || !view.IsValid()) {
            completionHandler();
            return;
        }
        BMessage message(B_WEBKIT_BROWSER_COMMAND);
        message.AddUInt32("command", B_WEBKIT_BROWSER_ACTIVATE_TAB);
        message.AddMessenger("view", view);
        message.AddUInt64("page_identifier", page.identifier().toUInt64());
        message.AddMessenger("window", window->messenger);
        message.AddUInt64("window_identifier", window->identifier);
        send(WTF::move(message), [completionHandler = WTF::move(completionHandler)](BrowserCommandBrokerHaiku::Result&&) mutable {
            completionHandler();
        });
    }

    void requestMaximizeWindowOfPage(WebAutomationSession&, WebPageProxy& page, CompletionHandler<void()>&& completionHandler) override
    {
        setWindowState(page, "maximized", WTF::move(completionHandler));
    }

    // Minimize and restore answer once the page has seen its visibility
    // change (at most a second later), as other drivers' do: a test that
    // restores the window and then checks document.hidden saw it still
    // hidden (transition-in-hidden-page, #183).
    void requestHideWindowOfPage(WebAutomationSession&, WebPageProxy& page, CompletionHandler<void()>&& completionHandler) override
    {
        setWindowState(page, "minimized", [page = WeakPtr { page }, completionHandler = WTF::move(completionHandler)]() mutable {
            answerWhenVisibilityIs(WTF::move(page), false, 100, WTF::move(completionHandler));
        });
    }

    void requestRestoreWindowOfPage(WebAutomationSession&, WebPageProxy& page, CompletionHandler<void()>&& completionHandler) override
    {
        setWindowState(page, "normal", [page = WeakPtr { page }, completionHandler = WTF::move(completionHandler)]() mutable {
            answerWhenVisibilityIs(WTF::move(page), true, 100, WTF::move(completionHandler));
        });
    }

    static void answerWhenVisibilityIs(WeakPtr<WebPageProxy> page, bool visible, unsigned attempts, CompletionHandler<void()>&& completionHandler)
    {
        if (!page || page->isClosed() || page->isViewVisible() == visible || !attempts) {
            completionHandler();
            return;
        }
        RunLoop::mainSingleton().dispatchAfter(10_ms, [page = WTF::move(page), visible, attempts, completionHandler = WTF::move(completionHandler)]() mutable {
            answerWhenVisibilityIs(WTF::move(page), visible, attempts - 1, WTF::move(completionHandler));
        });
    }

    BrowsingContextPresentation currentPresentationOfPage(WebAutomationSession&, WebPageProxy& page) override
    {
        auto window = windowOfPage(page);
        return window && window->pages.size() > 1 ? BrowsingContextPresentation::Tab : BrowsingContextPresentation::Window;
    }

    void didDisconnectFromRemote(WebAutomationSession& session) override
    {
        session.setClient(nullptr);
        RunLoop::mainSingleton().dispatch([session = Ref { session }] {
            if (RefPtr processPool = session->processPool()) {
                processPool->setAutomationSession(nullptr);
                releasePagesFromAutomationHaiku(*processPool);
            }
        });
    }

private:
    void send(BMessage&& message, BrowserCommandBrokerHaiku::Completion&& completion)
    {
        auto commands = m_commands.lock();
        if (!commands) {
            completion({ B_NO_INIT, { }, { } });
            return;
        }
        commands->request(automationCommandOwnerHaiku, WTF::move(message), WTF::move(completion));
    }

    std::optional<BrowserTabRegistryHaiku::Window> windowOfPage(WebPageProxy& page) const
    {
        auto tabs = m_tabs.lock();
        if (!tabs)
            return std::nullopt;
        auto tab = tabs->tab(page.identifier());
        return tab ? tabs->window(tab->windowIdentifier) : std::nullopt;
    }

    // A window showing one of the session's pages.
    std::optional<BrowserTabRegistryHaiku::Window> automationWindow(WebAutomationSession& session) const
    {
        RefPtr processPool = session.processPool();
        if (!processPool)
            return std::nullopt;
        for (auto& process : processPool->processes()) {
            for (auto& page : process->pages()) {
                if (!page->isControlledByAutomation())
                    continue;
                if (auto window = windowOfPage(page.get()); window && window->messenger.IsValid())
                    return window;
            }
        }
        return std::nullopt;
    }

    void setWindowState(WebPageProxy& page, const char* state, CompletionHandler<void()>&& completionHandler)
    {
        auto window = windowOfPage(page);
        if (!window) {
            completionHandler();
            return;
        }
        BMessage message(B_WEBKIT_BROWSER_COMMAND);
        message.AddUInt32("command", B_WEBKIT_BROWSER_SET_WINDOW_STATE);
        message.AddMessenger("window", window->messenger);
        message.AddUInt64("window_identifier", window->identifier);
        message.AddString("state", state);
        send(WTF::move(message), [completionHandler = WTF::move(completionHandler)](BrowserCommandBrokerHaiku::Result&&) mutable {
            completionHandler();
        });
    }

    String m_sessionIdentifier;
    std::weak_ptr<BrowserCommandBrokerHaiku> m_commands;
    std::weak_ptr<BrowserTabRegistryHaiku> m_tabs;
};

AutomationClientHaiku::AutomationClientHaiku(WebProcessPool& processPool, std::shared_ptr<BrowserCommandBrokerHaiku> commands, std::shared_ptr<BrowserTabRegistryHaiku> tabs, const String& browserName, const String& browserVersion)
    : m_processPool(processPool)
    , m_commands(WTF::move(commands))
    , m_tabs(WTF::move(tabs))
    , m_browserName(browserName.isEmpty() ? "Summit"_s : browserName)
    , m_browserVersion(browserVersion)
{
    Inspector::RemoteInspector::singleton().setClient(this);
}

AutomationClientHaiku::~AutomationClientHaiku()
{
    Inspector::RemoteInspector::singleton().setClient(nullptr);
}

void AutomationClientHaiku::requestAutomationSession(const String& sessionIdentifier, const Inspector::RemoteInspector::Client::SessionCapabilities& capabilities)
{
    ASSERT(isMainRunLoop());
    RefPtr processPool = m_processPool.get();
    if (!processPool)
        return;
    s_acceptInsecureCertsHaiku = capabilities.acceptInsecureCertificates;
    auto session = adoptRef(new WebAutomationSession());
    session->setSessionIdentifier(sessionIdentifier);
    session->setClient(makeUnique<AutomationSessionClientHaiku>(sessionIdentifier, m_commands, m_tabs));
    processPool->setAutomationSession(WTF::move(session));
}

void AutomationClientHaiku::closeAutomationSession()
{
    RunLoop::mainSingleton().dispatch([processPool = m_processPool] {
        RefPtr pool = processPool.get();
        if (!pool || !pool->automationSession())
            return;
        pool->automationSession()->setClient(nullptr);
        pool->setAutomationSession(nullptr);
        s_acceptInsecureCertsHaiku = false;
        releasePagesFromAutomationHaiku(*pool);
    });
}

} // namespace WebKit

#endif // ENABLE(REMOTE_INSPECTOR)
