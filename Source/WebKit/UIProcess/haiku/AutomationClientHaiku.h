/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(REMOTE_INSPECTOR)

#include "APIAutomationClient.h"
#include <JavaScriptCore/RemoteInspector.h>
#include <memory>
#include <wtf/WeakPtr.h>
#include <wtf/text/WTFString.h>

namespace WebKit {

class BrowserCommandBrokerHaiku;
class BrowserTabRegistryHaiku;
class WebProcessPool;

// WebDriver's way in (BWebKitContext::EnableRemoteAutomation): the remote
// inspector's client for one profile's process pool. A driver connected to
// the inspector socket starts a WebAutomationSession here; the session's
// browsing contexts are tabs the host browser opens when asked through the
// profile's browser command broker (OPEN_WINDOW / OPEN_TAB with automation),
// as it opens extensions' tabs. Main RunLoop only.
class AutomationClientHaiku final : public API::AutomationClient, Inspector::RemoteInspector::Client {
public:
    AutomationClientHaiku(WebProcessPool&, std::shared_ptr<BrowserCommandBrokerHaiku>, std::shared_ptr<BrowserTabRegistryHaiku>, const String& browserName, const String& browserVersion);
    ~AutomationClientHaiku();

private:
    // RemoteInspector::Client
    bool remoteAutomationAllowed() const override { return true; }
    String browserName() const override { return m_browserName; }
    String browserVersion() const override { return m_browserVersion; }
    void requestAutomationSession(const String&, const Inspector::RemoteInspector::Client::SessionCapabilities&) override;
    void closeAutomationSession() override;

    WeakPtr<WebProcessPool> m_processPool;
    std::weak_ptr<BrowserCommandBrokerHaiku> m_commands;
    std::weak_ptr<BrowserTabRegistryHaiku> m_tabs;
    String m_browserName;
    String m_browserVersion;
};

} // namespace WebKit

#endif // ENABLE(REMOTE_INSPECTOR)
