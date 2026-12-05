/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "SummitContentBlockerWPE.h"

#if ENABLE(CONTENT_EXTENSIONS) && USE(SUMMIT) && PLATFORM(WPE)

#include "APIContentRuleList.h"
#include "APIContentRuleListStore.h"
#include "APINavigation.h"
#include "APINavigationAction.h"
#include "APIPageConfiguration.h"
#include "APIWebsitePolicies.h"
#include "WebCompiledContentRuleList.h"
#include "WebFrameProxy.h"
#include "WebPageProxy.h"
#include "WebProcessPool.h"
#include "WebUserContentControllerProxy.h"
#include <WebCore/ContentExtensionError.h>
#include <WebCore/ContentExtensionParser.h>
#include <WebCore/ContentRuleListResults.h>
#include <glib.h>
#include <wtf/FastMalloc.h>
#include <wtf/FileSystem.h>
#include <wtf/MonotonicTime.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/text/MakeString.h>

namespace WebKit {

SummitContentBlockerWPE& SummitContentBlockerWPE::singleton()
{
    ASSERT(RunLoop::isMain());
    static NeverDestroyed<SummitContentBlockerWPE> blocker;
    return blocker.get();
}

void SummitContentBlockerWPE::releaseCompileMemory()
{
    // What a compile took (hundreds of megabytes for a list of a hundred
    // thousand rules) goes back to the system; the compiling thread is idle
    // by then. Phones have little memory to spare.
    RunLoop::mainSingleton().dispatchAfter(3_s, [] {
        WTF::releaseFastMallocFreeMemory();
    });
}

void SummitContentBlockerWPE::ready(const String& identifier, RefPtr<API::ContentRuleList>&& list, std::error_code error, Ready&& answer, double seconds)
{
    if (list && !error) {
        const auto& data = list->compiledRuleList().data();
        int64_t size = data.actionsSize + data.urlFiltersBytecodeSize + data.topURLFiltersBytecodeSize + data.frameURLFiltersBytecodeSize;
        m_lists.set(identifier, list.releaseNonNull());
        // A list compiled again replaces the one pages have.
        if (m_active.contains(identifier))
            applyEverywhere();
        answer({ }, size, seconds);
        return;
    }
    answer(error ? String::fromUTF8(error.message().c_str()) : "not compiled"_s, 0, seconds);
}

void SummitContentBlockerWPE::compile(const String& storePath, const String& identifier, String&& json, Ready&& answer)
{
    ASSERT(RunLoop::isMain());
    if (json.isEmpty() || storePath.isEmpty() || identifier.isEmpty()) {
        ready(identifier, nullptr, WebCore::ContentExtensions::ContentExtensionError::JSONInvalid, WTF::move(answer), 0);
        return;
    }
    // Lists without element hiding are parsed off this thread: WebKit only
    // parses on the main thread to check CSS selectors, and a list of a
    // hundred thousand rules takes seconds.
    auto selectors = json.contains("\"css-display-none\""_s) ? WebCore::ContentExtensions::CSSSelectorsAllowed::Yes : WebCore::ContentExtensions::CSSSelectorsAllowed::No;
    auto path = FileSystem::pathByAppendingComponent(storePath, makeString("ContentRuleList-"_s, FileSystem::encodeForFileName(identifier)));
    auto start = MonotonicTime::now();
    // A store for one operation: its work queue's thread, which parsed and
    // compiled, ends and leaves its memory to be reclaimed.
    API::ContentRuleListStore::storeWithPath(storePath)->compileContentRuleListFile(WTF::move(path), String { identifier }, WTF::move(json), selectors,
        [this, identifier, answer = WTF::move(answer), start](RefPtr<API::ContentRuleList> list, std::error_code error) mutable {
            ready(identifier, WTF::move(list), error, WTF::move(answer), (MonotonicTime::now() - start).seconds());
            releaseCompileMemory();
        });
}

void SummitContentBlockerWPE::lookUp(const String& storePath, const String& identifier, Ready&& answer)
{
    ASSERT(RunLoop::isMain());
    if (storePath.isEmpty() || identifier.isEmpty()) {
        ready(identifier, nullptr, API::ContentRuleListStore::Error::LookupFailed, WTF::move(answer), 0);
        return;
    }
    auto start = MonotonicTime::now();
    API::ContentRuleListStore::storeWithPath(storePath)->lookupContentRuleList(String { identifier },
        [this, identifier, answer = WTF::move(answer), start](RefPtr<API::ContentRuleList> list, std::error_code error) mutable {
            ready(identifier, WTF::move(list), error, WTF::move(answer), (MonotonicTime::now() - start).seconds());
        });
}

void SummitContentBlockerWPE::remove(const String& storePath, const String& identifier)
{
    ASSERT(RunLoop::isMain());
    if (storePath.isEmpty() || identifier.isEmpty())
        return;
    if (m_active.contains(identifier)) {
        m_active.removeAll(identifier);
        applyEverywhere();
    }
    m_lists.remove(identifier);
    API::ContentRuleListStore::storeWithPath(storePath)->removeContentRuleList(String { identifier }, [](std::error_code) { });
}

void SummitContentBlockerWPE::setActive(Vector<String>&& identifiers)
{
    ASSERT(RunLoop::isMain());
    Vector<String> active;
    for (auto& identifier : identifiers) {
        if (m_lists.contains(identifier) && !active.contains(identifier))
            active.append(identifier);
    }
    if (active == m_active)
        return;
    m_active = WTF::move(active);
    applyEverywhere();
}

void SummitContentBlockerWPE::setSitePolicy(const String& policy, const String& site, int32_t value)
{
    ASSERT(RunLoop::isMain());
    if (policy.isEmpty() || site.isEmpty())
        return;
    auto& sites = m_sitePolicies.ensure(policy, [] { return HashMap<String, int32_t> { }; }).iterator->value;
    if (value < 0)
        sites.remove(site.convertToASCIILowercase());
    else
        sites.set(site.convertToASCIILowercase(), value);
}

std::optional<int32_t> SummitContentBlockerWPE::sitePolicyForHost(const String& policy, const String& host) const
{
    auto sites = m_sitePolicies.find(policy);
    if (sites == m_sitePolicies.end() || sites->value.isEmpty())
        return std::nullopt;
    // example.com covers www.example.com and its other subdomains; "*" is
    // the default (WebViewContextHaiku::sitePolicyForHost and sitePolicy).
    String name = host.convertToASCIILowercase();
    while (!name.isEmpty()) {
        if (auto found = sites->value.find(name); found != sites->value.end())
            return found->value;
        auto dot = name.find('.');
        if (dot == notFound)
            break;
        name = name.substring(dot + 1);
    }
    if (auto fallback = sites->value.find("*"_s); fallback != sites->value.end())
        return fallback->value;
    return std::nullopt;
}

void SummitContentBlockerWPE::setEventHandler(EventHandler&& handler)
{
    ASSERT(RunLoop::isMain());
    m_eventHandler = WTF::move(handler);
}

void SummitContentBlockerWPE::apply(WebUserContentControllerProxy& controller)
{
    Vector<String> stale;
    for (auto& entry : controller.contentExtensionRules()) {
        auto* list = m_lists.get(entry.key);
        if (list && (!m_active.contains(entry.key) || list != entry.value.first.ptr()))
            stale.append(entry.key);
    }
    for (auto& name : stale)
        controller.removeContentRuleList(name);
    for (auto& name : m_active) {
        if (controller.contentExtensionRules().contains(name))
            continue;
        if (RefPtr list = m_lists.get(name))
            controller.addContentRuleList(*list);
    }
}

static bool isExtensionPageWPE(WebPageProxy& page)
{
#if ENABLE(WK_WEB_EXTENSIONS)
    return !page.configuration().requiredWebExtensionBaseURL().isEmpty();
#else
    UNUSED_PARAM(page);
    return false;
#endif
}

void SummitContentBlockerWPE::addPage(WebPageProxy& page)
{
    ASSERT(RunLoop::isMain());
    if (isExtensionPageWPE(page))
        return;
    // Kept for later changes of the lists, also while none are in use (the
    // compiled lists are looked up after the first pages exist).
    Ref controller = page.configuration().userContentController();
    m_controllers.add(controller.get());
    Ref workers = page.configuration().processPool().userContentControllerForRemoteWorkers();
    m_controllers.add(workers.get());
    if (m_active.isEmpty() && m_lists.isEmpty())
        return;
    apply(controller);
    // Its service workers.
    apply(workers);
}

void SummitContentBlockerWPE::applyEverywhere()
{
    for (auto& controller : m_controllers)
        apply(controller);
    for (auto& pool : WebProcessPool::allProcessPools())
        apply(pool->userContentControllerForRemoteWorkers());
}

RefPtr<API::WebsitePolicies> SummitContentBlockerWPE::navigationPolicies(WebPageProxy& page, API::NavigationAction& action, API::WebsitePolicies* given)
{
    ASSERT(RunLoop::isMain());
    RefPtr<API::WebsitePolicies> policies = given;
    // The lists a main-frame navigation leaves off: every one when the
    // blocker is off for the site; at Standard the "-aggressive" ones and
    // the marker that tells WebCore to spare the site's own requests
    // (ContentExtensionsBackend's Summit pass); the cookie notice and
    // annoyance groups where the user shows them. Frames and subresources
    // follow the main frame's choice. As UIProcess/haiku/WebView.cpp does.
    if (m_active.isEmpty() || isExtensionPageWPE(page) || !action.targetFrame() || !action.targetFrame()->isMainFrame()
        || !action.request().url().protocolIsInHTTPFamily())
        return policies;
    const auto host = action.request().url().host().toString();
    int32_t blockingLevel = sitePolicyForHost("content-blocker"_s, host).value_or(1);
    bool contentBlockerOff = !blockingLevel;
    bool cookieNoticesShown = sitePolicyForHost("cookie-notices"_s, host) == 0;
    bool annoyancesShown = sitePolicyForHost("annoyances"_s, host) == 0;
    HashSet<String> off;
    for (auto& identifier : m_active) {
        if (contentBlockerOff || (blockingLevel < 2 && identifier.endsWith("-aggressive"_s))
            || (cookieNoticesShown && identifier.startsWith("summit-cookies-"_s))
            || (annoyancesShown && identifier.startsWith("summit-annoyances-"_s)))
            off.add(identifier);
    }
    if (!contentBlockerOff && blockingLevel < 2)
        off.add(standardLevelMarker());
    // A copy: the policies the application gave may be shared.
    policies = policies ? policies->copy() : page.configuration().defaultWebsitePolicies().copy();
    policies->setContentExtensionEnablement({ WebCore::ContentExtensionDefaultEnablement::Enabled, WTF::move(off) });
    return policies;
}

void SummitContentBlockerWPE::sendEvent(WebPageProxy& page, const String& kind, const URL& url, const String& list, const String& type, const String& cname)
{
    if (!m_eventHandler)
        return;
    URL plain = url;
    plain.removeCredentials();
    URL plainPage { page.currentURL() };
    plainPage.removeCredentials();
    m_eventHandler(page.identifier().toUInt64(), kind, plain.string(), list, type, cname, plainPage.string());
}

void SummitContentBlockerWPE::contentRuleListNotification(WebPageProxy& page, const URL& url, const WebCore::ContentRuleListResults& results)
{
    ASSERT(RunLoop::isMain());
    // What Summit's lists did on the page (#319): WebCore's Summit pass adds
    // the request's type ("summit:type:"), a cookie notice hidden
    // ("summit:hidden") and a cloaked tracker ("summit:cloaked:<cname>").
    for (auto& [identifier, result] : results.results) {
        if (!identifier.startsWith("summit-"_s))
            continue;
        String kind, type, cname;
        for (auto& notification : result.notifications) {
            if (notification.startsWith("summit:type:"_s))
                type = notification.substring(12);
            else if (notification == "summit:hidden"_s)
                kind = "hidden"_s;
            else if (notification == "summit:cookies"_s)
                kind = "cookies"_s;
            else if (notification.startsWith("summit:cloaked:"_s)) {
                kind = "cloaked"_s;
                cname = notification.substring(15);
            }
        }
        if (kind.isEmpty())
            kind = result.redirected ? "redirected"_s : result.blockedLoad ? "blocked"_s : String();
        if (kind.isEmpty())
            continue;
        sendEvent(page, kind, url, identifier, type, cname);
    }
}

void SummitContentBlockerWPE::navigationCommitted(WebPageProxy& page, API::Navigation* navigation)
{
    // The page's address was upgraded to HTTPS (HTTPS-first, #342).
    if (!navigation)
        return;
    const auto& original = navigation->originalRequest().url();
    const auto& current = navigation->currentRequest().url();
    if (original.protocolIs("http"_s) && current.protocolIs("https"_s) && original.host() == current.host())
        sendEvent(page, "https"_s, current, { }, "document"_s, { });
}

} // namespace WebKit

using WebKit::SummitContentBlockerWPE;

// The application's side (libsummit's ContentBlockerJni.cpp, through
// dlsym): any thread; the work and the callbacks run on the main thread.
typedef void (*WebKitSummitContentRuleListReadyFunc)(guint64 request, const char* error, gint64 size, double seconds, gpointer userData);
typedef void (*WebKitSummitProtectionEventFunc)(guint64 page, const char* kind, const char* url, const char* list, const char* type,
    const char* cname, const char* pageURL, gpointer userData);
// Exported by webkitglib-symbols.map (webkit_*).
#define SUMMIT_BLOCKER_EXPORT __attribute__((visibility("default")))
extern "C" {
SUMMIT_BLOCKER_EXPORT void webkit_summit_content_blocker_compile(const char* storePath, const char* identifier, const char* sourcePath, guint64 request,
    WebKitSummitContentRuleListReadyFunc, gpointer userData);
SUMMIT_BLOCKER_EXPORT void webkit_summit_content_blocker_look_up(const char* storePath, const char* identifier, guint64 request,
    WebKitSummitContentRuleListReadyFunc, gpointer userData);
SUMMIT_BLOCKER_EXPORT void webkit_summit_content_blocker_remove(const char* storePath, const char* identifier);
SUMMIT_BLOCKER_EXPORT void webkit_summit_content_blocker_set_lists(const char* const* identifiers, gsize count);
SUMMIT_BLOCKER_EXPORT void webkit_summit_content_blocker_set_site_policy(const char* policy, const char* site, gint32 value);
SUMMIT_BLOCKER_EXPORT void webkit_summit_content_blocker_set_event_handler(WebKitSummitProtectionEventFunc, gpointer userData);
}

static void onMainThreadWPE(Function<void()>&& operation)
{
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
}

static String fromC(const char* text)
{
    return String::fromUTF8(text ? text : "").isolatedCopy();
}

static SummitContentBlockerWPE::Ready readyCallback(guint64 request, WebKitSummitContentRuleListReadyFunc callback, gpointer userData)
{
    return [request, callback, userData](const String& error, int64_t size, double seconds) {
        if (callback)
            callback(request, error.isEmpty() ? nullptr : makeUTF8CString(error).legacyCStringPointer(), size, seconds, userData);
    };
}

void webkit_summit_content_blocker_compile(const char* storePath, const char* identifier, const char* sourcePath, guint64 request,
    WebKitSummitContentRuleListReadyFunc callback, gpointer userData)
{
    // A list of a hundred thousand rules is some 25 MB: read here, on the
    // caller's thread, not on the engine's.
    String json;
    if (auto contents = FileSystem::readEntireFile(String::fromUTF8(sourcePath ? sourcePath : "")))
        json = String::fromUTF8(contents->span());
    onMainThreadWPE([store = fromC(storePath), identifier = fromC(identifier), json = WTF::move(json), answer = readyCallback(request, callback, userData)]() mutable {
        SummitContentBlockerWPE::singleton().compile(store, identifier, WTF::move(json), WTF::move(answer));
    });
}

void webkit_summit_content_blocker_look_up(const char* storePath, const char* identifier, guint64 request,
    WebKitSummitContentRuleListReadyFunc callback, gpointer userData)
{
    onMainThreadWPE([store = fromC(storePath), identifier = fromC(identifier), answer = readyCallback(request, callback, userData)]() mutable {
        SummitContentBlockerWPE::singleton().lookUp(store, identifier, WTF::move(answer));
    });
}

void webkit_summit_content_blocker_remove(const char* storePath, const char* identifier)
{
    onMainThreadWPE([store = fromC(storePath), identifier = fromC(identifier)] {
        SummitContentBlockerWPE::singleton().remove(store, identifier);
    });
}

void webkit_summit_content_blocker_set_lists(const char* const* identifiers, gsize count)
{
    Vector<String> names;
    for (gsize i = 0; identifiers && i < count; ++i)
        names.append(fromC(identifiers[i]));
    onMainThreadWPE([names = WTF::move(names)]() mutable {
        SummitContentBlockerWPE::singleton().setActive(WTF::move(names));
    });
}

void webkit_summit_content_blocker_set_site_policy(const char* policy, const char* site, gint32 value)
{
    onMainThreadWPE([policy = fromC(policy), site = fromC(site), value] {
        SummitContentBlockerWPE::singleton().setSitePolicy(policy, site, value);
    });
}

void webkit_summit_content_blocker_set_event_handler(WebKitSummitProtectionEventFunc handler, gpointer userData)
{
    onMainThreadWPE([handler, userData] {
        if (!handler) {
            SummitContentBlockerWPE::singleton().setEventHandler(nullptr);
            return;
        }
        SummitContentBlockerWPE::singleton().setEventHandler([handler, userData](uint64_t page, const String& kind, const String& url, const String& list,
            const String& type, const String& cname, const String& pageURL) {
            handler(page, makeUTF8CString(kind).legacyCStringPointer(), makeUTF8CString(url).legacyCStringPointer(), makeUTF8CString(list).legacyCStringPointer(), makeUTF8CString(type).legacyCStringPointer(), makeUTF8CString(cname).legacyCStringPointer(), makeUTF8CString(pageURL).legacyCStringPointer(), userData);
        });
    });
}

#endif // ENABLE(CONTENT_EXTENSIONS) && USE(SUMMIT) && PLATFORM(WPE)
