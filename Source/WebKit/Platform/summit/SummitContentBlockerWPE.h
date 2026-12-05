/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(CONTENT_EXTENSIONS) && USE(SUMMIT) && PLATFORM(WPE)

#include <system_error>
#include <wtf/Forward.h>
#include <wtf/Function.h>
#include <wtf/HashMap.h>
#include <wtf/Ref.h>
#include <wtf/RefPtr.h>
#include <wtf/Vector.h>
#include <wtf/WeakHashSet.h>
#include <wtf/text/StringHash.h>
#include <wtf/text/WTFString.h>

namespace API {
class ContentRuleList;
class NavigationAction;
class Navigation;
class WebsitePolicies;
}

namespace WebCore {
struct ContentRuleListResults;
}

namespace WebKit {

class WebPageProxy;
class WebUserContentControllerProxy;

// Summit's built-in ad and tracker blocker (#318, #346) on WPE (Android,
// Linux): what UIProcess/haiku/ContentBlockerHaiku.cpp and the blocker's part
// of UIProcess/haiku/WebView.cpp do on air/OS. The application (its shared
// ContentBlockerService, src/core) compiles the browser's content rule lists
// through webkit_summit_content_blocker_* and chooses which are in use; they
// apply to every page but extensions' and to the service workers of every
// process pool. Per site (the shields, #319): the blocking level, cookie
// notices and annoyances shown, as the main frame's navigation decides
// (website policies' content extension enablement). What the lists did on a
// page goes to the application's event handler. Main thread only.
class SummitContentBlockerWPE final {
public:
    static SummitContentBlockerWPE& singleton();

    using Ready = Function<void(const String& error, int64_t size, double seconds)>;
    // json: the list's source, read by the caller.
    void compile(const String& storePath, const String& identifier, String&& json, Ready&&);
    void lookUp(const String& storePath, const String& identifier, Ready&&);
    void remove(const String& storePath, const String& identifier);
    void setActive(Vector<String>&&);
    // "content-blocker" (0 off, 1 Standard, 2 Aggressive), "cookie-notices"
    // and "annoyances" (0 shown), for a site (its subdomains too) or "*"
    // (the default); a negative value forgets it.
    void setSitePolicy(const String& policy, const String& site, int32_t value);

    using EventHandler = Function<void(uint64_t page, const String& kind, const String& url, const String& list, const String& type,
        const String& cname, const String& pageURL)>;
    void setEventHandler(EventHandler&&);

    // A new page: gets the active lists before it loads anything.
    void addPage(WebPageProxy&);
    // A main-frame navigation's policies: the lists it leaves off.
    RefPtr<API::WebsitePolicies> navigationPolicies(WebPageProxy&, API::NavigationAction&, API::WebsitePolicies* given);
    // WebKitNavigationClient: what the lists did on the page.
    void contentRuleListNotification(WebPageProxy&, const URL&, const WebCore::ContentRuleListResults&);
    // A page whose address was upgraded to HTTPS.
    void navigationCommitted(WebPageProxy&, API::Navigation*);

    // Not a list: in a navigation's disabled lists it tells WebCore the site
    // is at Standard (its own requests are not blocked, #319).
    static String standardLevelMarker() { return "summit-level-standard"_s; }

private:
    friend class NeverDestroyed<SummitContentBlockerWPE>;
    SummitContentBlockerWPE() = default;
    void ready(const String& identifier, RefPtr<API::ContentRuleList>&&, std::error_code, Ready&&, double seconds);
    void releaseCompileMemory();
    void apply(WebUserContentControllerProxy&);
    void applyEverywhere();
    std::optional<int32_t> sitePolicyForHost(const String& policy, const String& host) const;
    void sendEvent(WebPageProxy&, const String& kind, const URL&, const String& list, const String& type, const String& cname);

    HashMap<String, Ref<API::ContentRuleList>> m_lists;
    Vector<String> m_active;
    HashMap<String, HashMap<String, int32_t>> m_sitePolicies;
    WeakHashSet<WebUserContentControllerProxy> m_controllers;
    EventHandler m_eventHandler;
};

} // namespace WebKit

#endif // ENABLE(CONTENT_EXTENSIONS) && USE(SUMMIT) && PLATFORM(WPE)
