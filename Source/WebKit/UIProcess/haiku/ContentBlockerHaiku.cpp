/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "ContentBlockerHaiku.h"

#include "WebKitView.h"

#if ENABLE(CONTENT_EXTENSIONS)

#include "APIContentRuleList.h"
#include "APIContentRuleListStore.h"
#include "APIPageConfiguration.h"
#include "NetworkProcessProxy.h"
#include "WebCompiledContentRuleList.h"
#include "WebPageProxy.h"
#include "WebProcessPool.h"
#include "WebUserContentControllerProxy.h"
#include "WebViewPrivate.h"
#include <WebCore/ContentExtensionError.h>
#include <wtf/FastMalloc.h>
#include <wtf/FileSystem.h>
#include <wtf/MonotonicTime.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/text/MakeString.h>

namespace WebKit {

ContentBlockerHaiku& ContentBlockerHaiku::singleton()
{
    ASSERT(RunLoop::isMain());
    static NeverDestroyed<ContentBlockerHaiku> blocker;
    return blocker.get();
}

Ref<API::ContentRuleListStore> ContentBlockerHaiku::store(const String& path)
{
    return API::ContentRuleListStore::storeWithPath(path);
}

void ContentBlockerHaiku::releaseCompileMemory()
{
    // Freed memory is returned to the system after a delay, and only when
    // the allocator is asked again; the compiling thread is idle by then.
    RunLoop::mainSingleton().dispatchAfter(3_s, [] {
        WTF::releaseFastMallocFreeMemory();
    });
}

void ContentBlockerHaiku::ready(const String& identifier, RefPtr<API::ContentRuleList>&& list, std::error_code error, BMessenger reply, uint64_t request, double seconds)
{
    BMessage message(B_WEBKIT_CONTENT_RULE_LIST_READY);
    message.AddString("identifier", makeUTF8CString(identifier).legacyCStringPointer());
    message.AddUInt64("request", request);
    message.AddDouble("seconds", seconds);
    if (list && !error) {
        const auto& data = list->compiledRuleList().data();
        message.AddInt64("size", static_cast<int64>(data.actionsSize + data.urlFiltersBytecodeSize + data.topURLFiltersBytecodeSize + data.frameURLFiltersBytecodeSize));
        m_lists.set(identifier, list.releaseNonNull());
        // A list compiled again replaces the one pages have.
        if (m_active.contains(identifier))
            applyEverywhere();
    } else
        message.AddString("error", error ? error.message().c_str() : "not compiled");
    if (reply.IsValid())
        reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
}

void ContentBlockerHaiku::compile(const String& storePath, const String& identifier, String&& json, BMessenger reply, uint64_t request)
{
    ASSERT(RunLoop::isMain());
    if (json.isEmpty() || storePath.isEmpty() || identifier.isEmpty()) {
        ready(identifier, nullptr, WebCore::ContentExtensions::ContentExtensionError::JSONInvalid, reply, request, 0);
        return;
    }
    // Lists without element hiding are parsed off this thread: WebKit only
    // parses on the main thread to check CSS selectors, and a list of a
    // hundred thousand rules takes seconds.
    auto selectors = json.contains("\"css-display-none\""_s) ? WebCore::ContentExtensions::CSSSelectorsAllowed::Yes : WebCore::ContentExtensions::CSSSelectorsAllowed::No;
    auto path = FileSystem::pathByAppendingComponent(storePath, makeString("ContentRuleList-"_s, FileSystem::encodeForFileName(identifier)));
    auto start = MonotonicTime::now();
    store(storePath)->compileContentRuleListFile(WTF::move(path), String { identifier }, WTF::move(json), selectors,
        [this, identifier, reply, request, start](RefPtr<API::ContentRuleList> list, std::error_code error) mutable {
            ready(identifier, WTF::move(list), error, reply, request, (MonotonicTime::now() - start).seconds());
            releaseCompileMemory();
        });
}

void ContentBlockerHaiku::lookUp(const String& storePath, const String& identifier, BMessenger reply, uint64_t request)
{
    ASSERT(RunLoop::isMain());
    if (storePath.isEmpty() || identifier.isEmpty()) {
        ready(identifier, nullptr, API::ContentRuleListStore::Error::LookupFailed, reply, request, 0);
        return;
    }
    auto start = MonotonicTime::now();
    store(storePath)->lookupContentRuleList(String { identifier },
        [this, identifier, reply, request, start](RefPtr<API::ContentRuleList> list, std::error_code error) mutable {
            ready(identifier, WTF::move(list), error, reply, request, (MonotonicTime::now() - start).seconds());
        });
}

void ContentBlockerHaiku::remove(const String& storePath, const String& identifier)
{
    ASSERT(RunLoop::isMain());
    if (storePath.isEmpty() || identifier.isEmpty())
        return;
    if (m_active.contains(identifier)) {
        m_active.removeAll(identifier);
        applyEverywhere();
    }
    m_lists.remove(identifier);
    store(storePath)->removeContentRuleList(String { identifier }, [](std::error_code) { });
}

void ContentBlockerHaiku::setActive(Vector<String>&& identifiers)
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

bool ContentBlockerHaiku::isBrowserList(const String& identifier)
{
    return singleton().m_lists.contains(identifier);
}

void ContentBlockerHaiku::apply(WebUserContentControllerProxy& controller)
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

static bool isExtensionPageHaiku(WebPageProxy& page)
{
#if ENABLE(WK_WEB_EXTENSIONS)
    return !page.configuration().requiredWebExtensionBaseURL().isEmpty();
#else
    UNUSED_PARAM(page);
    return false;
#endif
}

void ContentBlockerHaiku::addPage(WebPageProxy& page)
{
    ASSERT(RunLoop::isMain());
    if (m_active.isEmpty() || isExtensionPageHaiku(page))
        return;
    apply(page.configuration().userContentController());
    // Its service workers.
    apply(page.configuration().processPool().userContentControllerForRemoteWorkers());
}

void ContentBlockerHaiku::applyEverywhere()
{
    forEachLiveWebPageHaiku([this](WebPageProxy& page) {
        if (!isExtensionPageHaiku(page))
            apply(page.configuration().userContentController());
    });
    for (auto& pool : WebProcessPool::allProcessPools())
        apply(pool->userContentControllerForRemoteWorkers());
}

} // namespace WebKit

using WebKit::ContentBlockerHaiku;

static void onMainThreadHaiku(Function<void()>&& operation)
{
    if (RunLoop::isMain())
        operation();
    else
        RunLoop::mainSingleton().dispatch(WTF::move(operation));
}

void BWebKitCompileContentRuleList(const char* storePath, const char* identifier, const char* sourcePath, const BMessenger& reply, uint64 request)
{
    // A list of a hundred thousand rules is some 25 MB: read here, on the
    // caller's thread, not on the engine's.
    String json;
    if (auto contents = FileSystem::readEntireFile(String::fromUTF8(sourcePath ? sourcePath : "")))
        json = String::fromUTF8(contents->span());
    onMainThreadHaiku([store = String::fromUTF8(storePath ? storePath : "").isolatedCopy(), identifier = String::fromUTF8(identifier ? identifier : "").isolatedCopy(),
        json = WTF::move(json), reply, request]() mutable {
        ContentBlockerHaiku::singleton().compile(store, identifier, WTF::move(json), reply, request);
    });
}

void BWebKitLookUpContentRuleList(const char* storePath, const char* identifier, const BMessenger& reply, uint64 request)
{
    onMainThreadHaiku([store = String::fromUTF8(storePath ? storePath : "").isolatedCopy(), identifier = String::fromUTF8(identifier ? identifier : "").isolatedCopy(), reply, request] {
        ContentBlockerHaiku::singleton().lookUp(store, identifier, reply, request);
    });
}

void BWebKitRemoveContentRuleList(const char* storePath, const char* identifier)
{
    onMainThreadHaiku([store = String::fromUTF8(storePath ? storePath : "").isolatedCopy(), identifier = String::fromUTF8(identifier ? identifier : "").isolatedCopy()] {
        ContentBlockerHaiku::singleton().remove(store, identifier);
    });
}

void BWebKitSetContentRuleLists(const std::vector<std::string>& identifiers)
{
    Vector<String> names;
    for (auto& identifier : identifiers)
        names.append(String::fromUTF8(identifier.c_str()).isolatedCopy());
    onMainThreadHaiku([names = WTF::move(names)]() mutable {
        ContentBlockerHaiku::singleton().setActive(WTF::move(names));
    });
}

void BWebKitSetCloakedTrackerHosts(const std::vector<std::string>& hosts)
{
#if USE(SUMMIT)
    Vector<String> names;
    names.reserveInitialCapacity(hosts.size());
    for (auto& host : hosts)
        names.append(String::fromUTF8(host.c_str()).isolatedCopy());
    onMainThreadHaiku([names = WTF::move(names)]() mutable {
        WebKit::NetworkProcessProxy::setCloakedTrackerHostsHaiku(WTF::move(names));
    });
#else
    UNUSED_PARAM(hosts);
#endif
}

#else

void BWebKitCompileContentRuleList(const char*, const char* identifier, const char*, const BMessenger& reply, uint64 request)
{
    BMessage message(B_WEBKIT_CONTENT_RULE_LIST_READY);
    message.AddString("identifier", identifier ? identifier : "");
    message.AddUInt64("request", request);
    message.AddString("error", "not supported");
    if (reply.IsValid())
        reply.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
}

void BWebKitLookUpContentRuleList(const char* storePath, const char* identifier, const BMessenger& reply, uint64 request)
{
    BWebKitCompileContentRuleList(storePath, identifier, nullptr, reply, request);
}

void BWebKitRemoveContentRuleList(const char*, const char*) { }
void BWebKitSetContentRuleLists(const std::vector<std::string>&) { }
void BWebKitSetCloakedTrackerHosts(const std::vector<std::string>&) { }

#endif // ENABLE(CONTENT_EXTENSIONS)
