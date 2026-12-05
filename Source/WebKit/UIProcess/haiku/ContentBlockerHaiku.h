/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(CONTENT_EXTENSIONS)

#include <Messenger.h>
#include <SupportDefs.h>
#include <wtf/Forward.h>
#include <wtf/HashMap.h>
#include <wtf/Ref.h>
#include <wtf/Vector.h>
#include <wtf/text/StringHash.h>
#include <wtf/text/WTFString.h>

namespace API {
class ContentRuleList;
class ContentRuleListStore;
}

namespace WebKit {

class WebPageProxy;
class WebUserContentControllerProxy;

// Summit's built-in ad and tracker blocker (#318): the browser's own WebKit
// content rule lists (BWebKitCompileContentRuleList and the others in
// WebKitView.h). The active ones apply to every page of every context
// (normal, private, containers, web apps) and to the service workers of
// every process pool, ahead of any extension's lists, which are kept apart.
// Pages of an extension (popups, options, background) are left alone. Main
// thread only; the BWebKit* entry points dispatch there.
class ContentBlockerHaiku final {
public:
    static ContentBlockerHaiku& singleton();

    // json: the list's source, read by the caller (on its own thread).
    void compile(const String& storePath, const String& identifier, String&& json, BMessenger reply, uint64_t request);
    void lookUp(const String& storePath, const String& identifier, BMessenger reply, uint64_t request);
    void remove(const String& storePath, const String& identifier);
    void setActive(Vector<String>&&);

    // A new page: gets the active lists before it loads anything.
    void addPage(WebPageProxy&);
    // The active lists, for a navigation to a site the user excepted.
    const Vector<String>& activeIdentifiers() const { return m_active; }
    // Whether identifier names one of the browser's lists (not an
    // extension's): the page counts the requests these blocked.
    static bool isBrowserList(const String& identifier);
#if USE(SUMMIT)
    // Not a list: in a navigation's disabled lists it tells WebCore the site
    // is at Standard (its own requests are not blocked, #319).
    static String standardLevelMarker() { return "summit-level-standard"_s; }
#endif

private:
    friend class NeverDestroyed<ContentBlockerHaiku>;
    ContentBlockerHaiku() = default;
    // A store for one operation: not kept, so that its work queue's thread,
    // which parsed and compiled, ends and leaves its memory to be reclaimed.
    Ref<API::ContentRuleListStore> store(const String& path);
    // After a compile: what it took (hundreds of megabytes for a list of a
    // hundred thousand rules) goes back to the system.
    void releaseCompileMemory();
    void ready(const String& identifier, RefPtr<API::ContentRuleList>&&, std::error_code, BMessenger reply, uint64_t request, double seconds);
    void apply(WebUserContentControllerProxy&);
    void applyEverywhere();

    HashMap<String, Ref<API::ContentRuleList>> m_lists;
    Vector<String> m_active;
};

} // namespace WebKit

#endif // ENABLE(CONTENT_EXTENSIONS)
