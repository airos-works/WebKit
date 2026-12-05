/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "SummitContentBlocker.h"

#if ENABLE(CONTENT_EXTENSIONS) && USE(SUMMIT)

#include "CSSParserContext.h"
#include "CSSSelector.h"
#include "CSSSelectorList.h"
#include "CSSStyleSheet.h"
#include "Chrome.h"
#include "ChromeClient.h"
#include "CompiledContentExtension.h"
#include "ContentExtension.h"
#include "ContentExtensionActions.h"
#include "ContentExtensionRule.h"
#include "ContentRuleListResults.h"
#include "DOMWrapperWorld.h"
#include "Document.h"
#include "DocumentInlines.h"
#include "DocumentLoader.h"
#include "DocumentPage.h"
#include "Element.h"
#include "ExtensionStyleSheets.h"
#include "FrameLoader.h"
#include "JSDOMGlobalObject.h"
#include "LocalFrame.h"
#include "LocalFrameInlines.h"
#include "Page.h"
#include "RegistrableDomain.h"
#include "ScriptController.h"
#include "ScriptSourceCode.h"
#include "SpaceSplitString.h"
#include "StyleRule.h"
#include "StyleSheetContents.h"
#include "TypedElementDescendantIteratorInlines.h"
#include <JavaScriptCore/JSArray.h>
#include <JavaScriptCore/JSFunction.h>
#include <JavaScriptCore/JSGlobalObjectInlines.h>
#include <JavaScriptCore/JSLock.h>
#include <JavaScriptCore/ObjectConstructor.h>
#include <wtf/JSONValues.h>
#include <wtf/ListHashSet.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringBuilder.h>

namespace WebCore::ContentExtensions {

WTF_MAKE_TZONE_ALLOCATED_IMPL(SummitDocumentRequests);

static constexpr char16_t recordSeparator = 0x1E;
static constexpr char16_t unitSeparator = 0x1F;

bool isSummitContentRuleList(StringView identifier)
{
    // Extensions installed from a package are "summit-pkg-…" (the
    // application's ExtensionInstaller): their declarativeNetRequest lists
    // are no Summit lists (#366, #367).
    return identifier.startsWith("summit-"_s) && !identifier.startsWith("summit-pkg-"_s);
}

Ref<SummitLibrary> SummitLibrary::create(StringView text)
{
    Ref library = adoptRef(*new SummitLibrary);
    auto value = JSON::Value::parseJSON(text);
    RefPtr object = value ? value->asObject() : nullptr;
    if (!object)
        return library;
    library->prelude = object->getString("prelude"_s);
    library->procedural = object->getString("procedural"_s);
    library->generic = object->getString("generic"_s);
    if (RefPtr scriptlets = object->getObject("scriptlets"_s)) {
        for (auto& [name, entryValue] : *scriptlets) {
            RefPtr entry = entryValue->asObject();
            if (!entry)
                continue;
            Scriptlet scriptlet;
            scriptlet.functionName = entry->getString("fn"_s);
            scriptlet.source = entry->getString("source"_s);
            scriptlet.isolated = entry->getString("world"_s) == "ISOLATED"_s;
            scriptlet.priority = entry->getInteger("priority"_s).value_or(0);
            if (RefPtr dependencies = entry->getArray("deps"_s)) {
                for (auto& dependency : *dependencies) {
                    if (auto name = dependency->asString(); !name.isNull())
                        scriptlet.dependencies.append(name);
                }
            }
            if (!scriptlet.functionName.isEmpty() && !scriptlet.source.isEmpty())
                library->scriptlets.set(name, WTF::move(scriptlet));
        }
    }
    // "token\x1Fselector\x1Fexcluded,hosts" lines.
    auto map = object->getString("genericMap"_s);
    if (!library->generic.isEmpty() && !map.isEmpty()) {
        for (auto line : StringView(map).split('\n')) {
            auto first = line.find(unitSeparator);
            if (first == notFound)
                continue;
            auto second = line.find(unitSeparator, first + 1);
            auto token = line.left(first).toString();
            GenericSelector entry;
            entry.selector = (second == notFound ? line.substring(first + 1) : line.substring(first + 1, second - first - 1)).toString();
            if (second != notFound) {
                for (auto host : line.substring(second + 1).split(','))
                    entry.excludedHosts.append(host.toString());
            }
            if (token.isEmpty() || entry.selector.isEmpty())
                continue;
            library->genericSelectors.ensure(token, [] { return Vector<GenericSelector> { }; }).iterator->value.append(WTF::move(entry));
        }
    }
    return library;
}

RefPtr<SummitLibrary> summitLibrary(const ContentExtension& list)
{
    if (list.m_summitLibrary)
        return *list.m_summitLibrary;
    RefPtr<SummitLibrary> library;
    // The list's first rule, so its first action.
    auto actions = list.compiledExtension().serializedActions();
    if (!actions.empty()) {
        auto action = DeserializedAction::deserialize(actions, 0);
        if (auto* notify = std::get_if<NotifyAction>(&action.data()); notify && notify->string.startsWith("summit:library:"_s))
            library = SummitLibrary::create(StringView(notify->string).substring(15));
    }
    list.m_summitLibrary = library;
    return library;
}

// host is one of hosts, or under one of them.
static bool hostIsAmong(StringView host, StringView hosts)
{
    if (hosts.isEmpty() || host.isEmpty())
        return false;
    for (auto entry : hosts.split(',')) {
        if (host == entry)
            return true;
        if (host.length() > entry.length() && host.endsWith(entry) && host[host.length() - entry.length() - 1] == '.')
            return true;
    }
    return false;
}

static bool hostIsAmong(StringView host, const Vector<String>& hosts)
{
    for (auto& entry : hosts) {
        if (hostIsAmong(host, StringView(entry)))
            return true;
    }
    return false;
}

void SummitDocumentRequests::reset()
{
    m_scriptlets.clear();
    m_procedural.clear();
    m_styles.clear();
    m_generic.clear();
    m_genericAlways.clear();
    m_contentSecurityPolicies.clear();
    m_checksHiddenNotices = false;
}

bool SummitDocumentRequests::add(const ContentExtension& list, const String& notification, const URL& url, bool standardLevel)
{
    if (!notification.startsWith("summit:"_s))
        return false;
    if (notification == "summit:generic"_s) {
        // Aggressive hides these by rule ("-aggressive" lists).
        if (!standardLevel)
            return true;
        if (RefPtr library = summitLibrary(list); library && !library->genericSelectors.isEmpty() && !m_generic.contains(library))
            m_generic.append(WTF::move(library));
        return true;
    }
    if (notification == "summit:generic-always"_s) {
        RefPtr library = summitLibrary(list);
        if (library && !library->genericSelectors.isEmpty() && !m_genericAlways.containsIf([&](auto& entry) { return entry.first == library; }))
            m_genericAlways.append({ WTF::move(library), list.identifier().startsWith("summit-cookies-"_s) });
        return true;
    }
    auto kindEnd = notification.find(':', 7);
    if (kindEnd == notFound)
        return true;
    auto kind = StringView(notification).substring(7, kindEnd - 7);
    auto rest = StringView(notification).substring(kindEnd + 1);
    auto record = rest.find(recordSeparator);
    if (record == notFound)
        return true;
    if (hostIsAmong(url.host(), rest.left(record)))
        return true;
    auto body = rest.substring(record + 1);
    if (kind == "js"_s) {
        RefPtr library = summitLibrary(list);
        if (!library)
            return true;
        auto units = body.toString().splitAllowingEmptyEntries(unitSeparator);
        if (units.isEmpty() || !library->scriptlets.contains(units[0]))
            return true;
        ScriptletCall call { library, units[0], { } };
        for (size_t i = 1; i < units.size(); ++i)
            call.arguments.append(units[i]);
        m_scriptlets.append(WTF::move(call));
    } else if (kind == "proc"_s) {
        if (RefPtr library = summitLibrary(list); library && !library->procedural.isEmpty())
            m_procedural.append({ WTF::move(library), body.toString() });
    } else if (kind == "css"_s) {
        auto unit = body.find(unitSeparator);
        if (unit != notFound)
            m_styles.append({ body.left(unit).toString(), body.substring(unit + 1).toString() });
    }
    return true;
}

static DOMWrapperWorld& summitWorld()
{
    static NeverDestroyed<Ref<DOMWrapperWorld>> world = ScriptController::createWorld("Summit content blocker"_s, ScriptController::WorldType::User);
    return world.get();
}

static void installFunction(LocalFrame& frame, ASCIILiteral name, JSC::NativeFunction function)
{
    auto* globalObject = frame.script().globalObject(summitWorld());
    if (!globalObject)
        return;
    auto& vm = globalObject->vm();
    JSC::JSLockHolder lock(vm);
    auto* jsFunction = JSC::JSFunction::create(vm, globalObject, 1, String(name), function, JSC::ImplementationVisibility::Public);
    globalObject->putDirect(vm, JSC::Identifier::fromString(vm, String(name)), jsFunction);
}

static RefPtr<Document> documentOf(JSC::JSGlobalObject* globalObject)
{
    auto* domGlobalObject = dynamicDowncast<JSDOMGlobalObject>(globalObject);
    if (!domGlobalObject)
        return nullptr;
    return dynamicDowncast<Document>(domGlobalObject->scriptExecutionContext());
}

static JSC_DECLARE_HOST_FUNCTION(summitGenericLookup);
static JSC_DECLARE_HOST_FUNCTION(summitGenericHide);
static JSC_DECLARE_HOST_FUNCTION(summitNoticeCheck);

JSC_DEFINE_HOST_FUNCTION(summitGenericLookup, (JSC::JSGlobalObject* globalObject, JSC::CallFrame* callFrame))
{
    auto& vm = globalObject->vm();
    auto scope = DECLARE_THROW_SCOPE(vm);
    Vector<String> tokens;
    if (auto* array = dynamicDowncast<JSC::JSArray>(callFrame->argument(0))) {
        unsigned length = std::min<unsigned>(array->length(), 100000);
        for (unsigned i = 0; i < length; ++i) {
            auto value = array->getIndex(globalObject, i);
            RETURN_IF_EXCEPTION(scope, { });
            if (!value.isString())
                continue;
            auto token = value.toWTFString(globalObject);
            RETURN_IF_EXCEPTION(scope, { });
            tokens.append(WTF::move(token));
        }
    }
    Vector<String> selectors;
    if (RefPtr document = documentOf(globalObject)) {
        if (RefPtr loader = document->loader())
            selectors = loader->summitRequests().genericSelectors(tokens, document->url().host().toString());
    }
    JSC::MarkedArgumentBuffer values;
    for (auto& selector : selectors)
        values.append(JSC::jsString(vm, selector));
    RELEASE_AND_RETURN(scope, JSC::JSValue::encode(JSC::constructArray(globalObject, static_cast<JSC::ArrayAllocationProfile*>(nullptr), values)));
}

// generic.js's always-hidden selectors ("!c<selector>" of a cookie notice
// list, "!a<selector>" of another annoyance list), as genericSelectors()
// gave them: to the document's sheets, where the cookie notice check finds
// them too.
JSC_DEFINE_HOST_FUNCTION(summitGenericHide, (JSC::JSGlobalObject* globalObject, JSC::CallFrame* callFrame))
{
    auto& vm = globalObject->vm();
    auto scope = DECLARE_THROW_SCOPE(vm);
    Vector<String> cookieNotices, annoyances;
    if (auto* array = dynamicDowncast<JSC::JSArray>(callFrame->argument(0))) {
        unsigned length = std::min<unsigned>(array->length(), 10000);
        for (unsigned i = 0; i < length; ++i) {
            auto value = array->getIndex(globalObject, i);
            RETURN_IF_EXCEPTION(scope, { });
            if (!value.isString())
                continue;
            auto text = value.toWTFString(globalObject);
            RETURN_IF_EXCEPTION(scope, { });
            // A selector, never a rule's end or another rule.
            if (text.length() < 3 || text.length() > 4096 || text[0] != '!' || text.contains('{') || text.contains('}'))
                continue;
            if (text[1] == 'c')
                cookieNotices.append(text.substring(2));
            else if (text[1] == 'a')
                annoyances.append(text.substring(2));
        }
    }
    if (RefPtr document = documentOf(globalObject)) {
        if (!cookieNotices.isEmpty())
            protect(document->extensionStyleSheets())->summitAddDisplayNoneSelectors("summit-cookies-generic"_s, cookieNotices);
        if (!annoyances.isEmpty())
            protect(document->extensionStyleSheets())->summitAddDisplayNoneSelectors("summit-annoyances-generic"_s, annoyances);
    }
    return JSC::JSValue::encode(JSC::jsUndefined());
}

JSC_DEFINE_HOST_FUNCTION(summitNoticeCheck, (JSC::JSGlobalObject* globalObject, JSC::CallFrame*))
{
    RefPtr document = documentOf(globalObject);
    if (!document || !summitDocumentHidesCookieNotice(*document))
        return JSC::JSValue::encode(JSC::jsBoolean(false));
    if (RefPtr page = document->page()) {
        // To the application as a notification of the cookie notice list.
        ContentRuleListResults results;
        results.summary.hasNotifications = true;
        ContentRuleListResults::Result result;
        result.notifications.append("summit:hidden"_s);
        results.results.append({ "summit-cookies-hiding"_s, WTF::move(result) });
        page->chrome().client().contentRuleListNotification(document->url(), results);
    }
    return JSC::JSValue::encode(JSC::jsBoolean(true));
}

static String quoted(const String& text)
{
    StringBuilder builder;
    builder.appendQuotedJSONString(text);
    return builder.toString();
}

// uBlock Origin's :style() declarations, each !important so that the page's
// own styles do not win.
static String importantDeclarations(StringView declarations)
{
    StringBuilder builder;
    for (auto declaration : declarations.split(';')) {
        auto trimmed = declaration.trim(isASCIIWhitespace<char16_t>);
        if (trimmed.isEmpty())
            continue;
        builder.append(trimmed);
        if (!trimmed.endsWithIgnoringASCIICase("!important"_s))
            builder.append(" !important"_s);
        builder.append("; "_s);
    }
    return builder.toString();
}

void SummitDocumentRequests::injectAtDocumentStart(LocalFrame& frame)
{
    RefPtr document = frame.document();
    if (!document)
        return;
    auto sourceURL = [](ASCIILiteral name) {
        return URL { makeString("summit-content-blocker://"_s, name) };
    };

    // Styles, before the first layout.
    if (!m_styles.isEmpty()) {
        StringBuilder css;
        for (auto& [selector, declarations] : m_styles)
            css.append(selector, " { "_s, importantDeclarations(declarations), "}\n"_s);
        auto contents = StyleSheetContents::create(CSSParserContext(*document));
        contents->setIsUserStyleSheet(true);
        contents->parseString(css.toString());
        protect(document->extensionStyleSheets())->addUserStyleSheet(WTF::move(contents));
    }

    // Scriptlets: one function per world, the prelude, each needed source
    // once (dependencies first), then each call, the highest priority first.
    for (bool isolated : { false, true }) {
        Vector<const ScriptletCall*> calls;
        HashMap<String, const SummitLibrary::Scriptlet*> scriptlets;
        String prelude;
        for (auto& call : m_scriptlets) {
            auto found = call.library->scriptlets.find(call.name);
            if (found == call.library->scriptlets.end() || found->value.isolated != isolated)
                continue;
            calls.append(&call);
            if (prelude.isEmpty())
                prelude = call.library->prelude;
        }
        if (calls.isEmpty())
            continue;
        auto priority = [](const ScriptletCall* call) {
            return call->library->scriptlets.find(call->name)->value.priority;
        };
        std::ranges::stable_sort(calls, [&](auto* a, auto* b) {
            return priority(a) > priority(b);
        });
        ListHashSet<String> needed;
        StringBuilder script;
        script.append("(function() {\n"_s, prelude, '\n');
        for (auto* call : calls) {
            const auto& scriptlet = call->library->scriptlets.find(call->name)->value;
            for (auto& dependency : scriptlet.dependencies) {
                if (needed.add(dependency).isNewEntry) {
                    if (auto found = call->library->scriptlets.find(dependency); found != call->library->scriptlets.end())
                        script.append(found->value.source, '\n');
                }
            }
            if (needed.add(call->name).isNewEntry)
                script.append(scriptlet.source, '\n');
        }
        for (auto* call : calls) {
            const auto& scriptlet = call->library->scriptlets.find(call->name)->value;
            script.append("try { "_s, scriptlet.functionName, '(');
            for (size_t i = 0; i < call->arguments.size(); ++i)
                script.append(i ? ", "_s : ""_s, quoted(call->arguments[i]));
            script.append("); } catch (e) { }\n"_s);
        }
        script.append("})();"_s);
        protect(frame.script())->evaluateInWorldIgnoringException(ScriptSourceCode(script.toString(), JSC::SourceTaintedOrigin::Untainted,
            sourceURL(isolated ? "scriptlets-isolated.js"_s : "scriptlets.js"_s)), isolated ? summitWorld() : mainThreadNormalWorldSingleton());
    }

    // Procedural filters.
    if (!m_procedural.isEmpty()) {
        StringBuilder script;
        script.append('(', m_procedural[0].first->procedural, ")(["_s);
        for (size_t i = 0; i < m_procedural.size(); ++i)
            script.append(i ? ","_s : ""_s, quoted(m_procedural[i].second));
        script.append("]);"_s);
        protect(frame.script())->evaluateInWorldIgnoringException(ScriptSourceCode(script.toString(), JSC::SourceTaintedOrigin::Untainted,
            sourceURL("procedural.js"_s)), summitWorld());
    }

    // Standard's generic hiding (#321) and that of cookie notices (#337),
    // with the top document's site.
    if ((!m_generic.isEmpty() || !m_genericAlways.isEmpty()) && document->url().protocolIsInHTTPFamily()) {
        installFunction(frame, "summitGenericLookup"_s, summitGenericLookup);
        installFunction(frame, "summitGenericHide"_s, summitGenericHide);
        auto site = RegistrableDomain { document->firstPartyForCookies() }.string();
        auto& source = m_generic.isEmpty() ? m_genericAlways[0].first->generic : m_generic[0]->generic;
        protect(frame.script())->evaluateInWorldIgnoringException(ScriptSourceCode(makeString('(', source,
            ")(globalThis.summitGenericLookup, "_s, quoted(site), ", globalThis.summitGenericHide);"_s), JSC::SourceTaintedOrigin::Untainted, sourceURL("generic.js"_s)), summitWorld());
    }

    // Cookie notices hidden (#337): looked for once, two seconds after the
    // page loaded.
    if (m_checksHiddenNotices && frame.isMainFrame()) {
        installFunction(frame, "summitNoticeCheck"_s, summitNoticeCheck);
        protect(frame.script())->evaluateInWorldIgnoringException(ScriptSourceCode(
            "(function(check) { const later = () => setTimeout(check, 2000); "
            "if (document.readyState === 'complete') later(); else addEventListener('load', later, { once: true }); })(globalThis.summitNoticeCheck);"_s,
            JSC::SourceTaintedOrigin::Untainted, sourceURL("notices.js"_s)), summitWorld());
    }

    m_scriptlets.clear();
    m_procedural.clear();
    m_styles.clear();
    m_checksHiddenNotices = false;
}

Vector<String> SummitDocumentRequests::genericSelectors(const Vector<String>& tokens, const String& host) const
{
    ListHashSet<String> selectors;
    auto look = [&](const SummitLibrary& library, ASCIILiteral mark) {
        for (auto& token : tokens) {
            for (auto prefix : { "."_s, "#"_s }) {
                auto found = library.genericSelectors.find(makeString(prefix, token));
                if (found == library.genericSelectors.end())
                    continue;
                for (auto& entry : found->value) {
                    if (!hostIsAmong(host, entry.excludedHosts))
                        selectors.add(makeString(mark, entry.selector));
                }
            }
        }
    };
    for (auto& library : m_generic)
        look(*library, ""_s);
    for (auto& [library, cookieNotices] : m_genericAlways)
        look(*library, cookieNotices ? "!c"_s : "!a"_s);
    return copyToVector(selectors);
}

// A cookie notice list's selectors by the id or class their subject
// element must have ("#cookie-banner", ".cc-window"); those without one in
// "".
using NoticeIndex = HashMap<String, Vector<String>>;

static void indexSelectors(const StyleSheetContents& contents, NoticeIndex& index)
{
    for (auto& rule : contents.childRules()) {
        auto* styleRule = dynamicDowncast<StyleRule>(rule.get());
        if (!styleRule)
            continue;
        for (auto& complexSelector : styleRule->selectorList()) {
            String key = emptyString();
            for (auto* simple = &complexSelector; simple; simple = simple->followingInCompound()) {
                if (simple->match() == CSSSelector::Match::Id) {
                    key = makeString('#', simple->value());
                    break;
                }
                if (simple->match() == CSSSelector::Match::Class && key.isEmpty())
                    key = makeString('.', simple->value());
            }
            index.ensure(key, [] { return Vector<String> { }; }).iterator->value.append(complexSelector.selectorText());
        }
    }
}

bool summitDocumentHidesCookieNotice(Document& document)
{
    // The shared sheets of the lists' generic rules are indexed once each.
    static NeverDestroyed<Vector<std::pair<Ref<StyleSheetContents>, NoticeIndex>>> cache;
    NoticeIndex documentIndex;
    Vector<const NoticeIndex*> indexes;
    Vector<Ref<StyleSheetContents>> shared, own;
    protect(document.extensionStyleSheets())->summitContentExtensionSheets("summit-cookies-"_s, shared, own);
    // The sheets of selectors for this document's site.
    for (auto& contents : own)
        indexSelectors(contents, documentIndex);
    for (auto& contents : shared) {
        auto found = cache->findIf([&](auto& entry) { return entry.first.ptr() == contents.ptr(); });
        if (found == notFound) {
            NoticeIndex index;
            indexSelectors(contents, index);
            if (cache->size() >= 4)
                cache->removeAt(0);
            cache->append({ contents, WTF::move(index) });
            found = cache->size() - 1;
        }
        indexes.append(&cache.get()[found].second);
    }
    indexes.append(&documentIndex);

    auto matches = [](Element& element, const Vector<String>& selectors) {
        for (auto& selector : selectors) {
            auto result = element.matches(selector);
            if (!result.hasException() && result.returnValue())
                return true;
        }
        return false;
    };
    for (Ref element : descendantsOfType<Element>(document)) {
        if (element->hasID()) {
            auto key = makeString('#', element->getIdAttribute());
            for (auto* index : indexes) {
                if (auto found = index->find(key); found != index->end() && matches(element, found->value))
                    return true;
            }
        }
        if (element->hasClass()) {
            const auto& classes = element->classNames();
            for (unsigned i = 0; i < classes.size(); ++i) {
                auto key = makeString('.', classes[i]);
                for (auto* index : indexes) {
                    if (auto found = index->find(key); found != index->end() && matches(element, found->value))
                        return true;
                }
            }
        }
    }
    // Selectors without an id or class: a few, over the whole document.
    unsigned tried = 0;
    for (auto* index : indexes) {
        auto found = index->find(emptyString());
        if (found == index->end())
            continue;
        for (auto& selector : found->value) {
            if (++tried > 200)
                return false;
            auto result = document.querySelector(selector);
            if (!result.hasException() && result.returnValue())
                return true;
        }
    }
    return false;
}

} // namespace WebCore::ContentExtensions

#endif // ENABLE(CONTENT_EXTENSIONS) && USE(SUMMIT)
