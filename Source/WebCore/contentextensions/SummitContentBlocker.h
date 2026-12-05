/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(CONTENT_EXTENSIONS) && USE(SUMMIT)

#include <wtf/HashMap.h>
#include <wtf/RefCounted.h>
#include <wtf/RefPtr.h>
#include <wtf/Vector.h>
#include <wtf/text/StringHash.h>
#include <wtf/text/WTFString.h>

namespace WebCore {

class Document;
class LocalFrame;

namespace ContentExtensions {

class ContentExtension;

// Summit's own content rule lists ("summit-*", the application's
// core/ContentBlocker.cpp makes them from filter lists, #318 #321) carry,
// besides WebKit's actions, notifications WebKit does not pass on:
// - the list's first rule, which matches nothing, "summit:library:<json>":
//   the scriptlets its rules call, the procedural filter engine, Standard's
//   generic element hiding and its selectors by class and id;
// - on document loads of the frames they apply to:
//   "summit:js:<hosts>\x1E<scriptlet>\x1F<argument>..." a scriptlet,
//   "summit:proc:<hosts>\x1E<selector>" a procedural filter,
//   "summit:css:<hosts>\x1E<selector>\x1F<declarations>" a style,
//   "summit:generic" Standard's generic hiding (cancelled by $generichide),
//   "summit:generic-always" the same lookup for a list whose generic
//   selectors are hidden whoever's content they are (cookie notices),
//   where <hosts> are those (and their subdomains) it does not apply on.
// They are run at the start of the document (its first element), before
// any of the page's scripts: scriptlets in the page's world or Summit's
// isolated one, as each asks; procedural filters and generic hiding in the
// isolated one; styles as user style sheets.
class SummitLibrary : public RefCounted<SummitLibrary> {
public:
    static Ref<SummitLibrary> create(StringView json);

    struct Scriptlet {
        String functionName;
        String source;
        Vector<String> dependencies;
        bool isolated { false };
        int priority { 0 };
    };
    String prelude;
    HashMap<String, Scriptlet> scriptlets;
    String procedural;
    String generic;
    // ".ad-banner" -> the generic selectors that start with it.
    struct GenericSelector {
        String selector;
        Vector<String> excludedHosts;
    };
    HashMap<String, Vector<GenericSelector>> genericSelectors;

private:
    SummitLibrary() = default;
};

// The library of one of Summit's compiled lists, read once (null when it has
// none).
RefPtr<SummitLibrary> summitLibrary(const ContentExtension&);

// Whether identifier names one of Summit's lists (not an extension's
// "summit-pkg-" declarativeNetRequest list).
bool isSummitContentRuleList(StringView identifier);

// What Summit's lists asked for a document being loaded: its DocumentLoader
// keeps it from the request of the document to its start.
class SummitDocumentRequests {
    WTF_MAKE_TZONE_ALLOCATED(SummitDocumentRequests);
public:
    // A new request of the document (a redirect asks again).
    void reset();
    // A notification of list on the document's load at url; true when it
    // was Summit's (it is not passed to the application). Standard's
    // generic hiding is only taken at Standard (standardLevel).
    bool add(const ContentExtension& list, const String& notification, const URL& url, bool standardLevel);
    // A Content-Security-Policy $csp rules add to the document's response.
    void addContentSecurityPolicy(const String& policy) { m_contentSecurityPolicies.append(policy); }
    const Vector<String>& contentSecurityPolicies() const { return m_contentSecurityPolicies; }
    // Cookie notices are hidden on the page: look whether one was, a while
    // after it loaded (#337).
    void setChecksHiddenNotices() { m_checksHiddenNotices = true; }

    // At the start of the frame's document (LocalFrame::injectUserScripts).
    void injectAtDocumentStart(LocalFrame&);
    // generic.js's lookup: the selectors that start with ".token" or
    // "#token" for each token and apply on host; those always hidden as
    // "!c<selector>" (a cookie notice list's) or "!a<selector>" (another).
    Vector<String> genericSelectors(const Vector<String>& tokens, const String& host) const;

private:
    struct ScriptletCall {
        RefPtr<SummitLibrary> library;
        String name;
        Vector<String> arguments;
    };
    Vector<ScriptletCall> m_scriptlets;
    Vector<std::pair<RefPtr<SummitLibrary>, String>> m_procedural;
    Vector<std::pair<String, String>> m_styles;
    Vector<RefPtr<SummitLibrary>> m_generic;
    // Libraries whose generic selectors are always hidden, and whether they
    // are a cookie notice list's.
    Vector<std::pair<RefPtr<SummitLibrary>, bool>> m_genericAlways;
    Vector<String> m_contentSecurityPolicies;
    bool m_checksHiddenNotices { false };
};

// Summit's notice check: whether hiding rules of a "summit-cookies-" list
// hide an element of document (#337).
bool summitDocumentHidesCookieNotice(Document&);

} // namespace ContentExtensions
} // namespace WebCore

#endif // ENABLE(CONTENT_EXTENSIONS) && USE(SUMMIT)
