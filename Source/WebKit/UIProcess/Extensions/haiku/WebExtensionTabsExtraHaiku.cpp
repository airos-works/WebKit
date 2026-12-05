/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "WebExtensionTabsExtraHaiku.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "APIContentWorld.h"
#include "BrowserTabRegistryHaiku.h"
#include "ContentWorldShared.h"
#include "ImageOptions.h"
#include "JavaScriptEvaluationResult.h"
#include "PageLoadState.h"
#include "RunJavaScriptParameters.h"
#include "WebExtensionContext.h"
#include "WebExtensionController.h"
#include "WebExtensionPermission.h"
#include "WebExtensionTab.h"
#include "WebExtensionUtilities.h"
#include "WebExtensionWindow.h"
#include "WebFindOptions.h"
#include "WebKitContext.h"
#include "WebPageProxy.h"
#include "SummitHaikuTypes.h"
#include <WebCore/RunJavaScriptParameters.h>
#include <WebCore/ShareableBitmap.h>
#include <wtf/Box.h>
#include <wtf/HashMap.h>
#include <wtf/HashSet.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/text/StringToIntegerConversion.h>
#include <wtf/text/MakeString.h>
#include <cstring>
#if !PLATFORM(HAIKU)
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <skia/core/SkImage.h>
#include <skia/core/SkPixmap.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END
#endif

namespace WebKit {

using Completion = WebExtensionJSONCompletionHaiku;

static std::optional<WebExtensionTabIdentifier> tabIdentifierFromJSON(const JSON::Object& object, const String& key)
{
    auto number = object.getDouble(key);
    if (!number)
        return std::nullopt;
    return toWebExtensionTabIdentifier(*number);
}

// The tab named by tabId, else the active tab of the last focused window
// (Firefox's default for tabs.print(), captureTab(), find.find()...).
static RefPtr<WebExtensionTab> tabOrActiveTab(WebExtensionContext& context, const JSON::Object& arguments)
{
    if (arguments.getValue("tabId"_s) && arguments.getValue("tabId"_s)->type() != JSON::Value::Type::Null) {
        auto identifier = tabIdentifierFromJSON(arguments, "tabId"_s);
        RefPtr tab = identifier ? context.getTab(*identifier) : nullptr;
        return tab && tab->isOpen() && tab->extensionHasAccess() ? tab : nullptr;
    }
    RefPtr window = context.frontmostWindow();
    RefPtr tab = window ? window->activeTab() : nullptr;
    return tab && tab->extensionHasAccess() ? tab : nullptr;
}

// tabIds: a tab identifier or an array of them.
static std::optional<Vector<Ref<WebExtensionTab>>> tabsFromJSON(WebExtensionContext& context, const JSON::Object& arguments, const String& apiName, Completion& completion)
{
    Vector<Ref<WebExtensionTab>> result;
    RefPtr value = arguments.getValue("tabIds"_s);
    Vector<double> numbers;
    if (value && value->asDouble())
        numbers.append(*value->asDouble());
    else if (RefPtr array = value ? value->asArray() : nullptr) {
        for (auto& entry : *array) {
            auto number = entry->asDouble();
            if (!number) {
                completion(toWebExtensionError(apiName, "tabIds"_s, "a tab identifier or an array of them is expected"_s));
                return std::nullopt;
            }
            numbers.append(*number);
        }
    } else {
        completion(toWebExtensionError(apiName, "tabIds"_s, "a tab identifier or an array of them is expected"_s));
        return std::nullopt;
    }
    for (auto number : numbers) {
        auto identifier = toWebExtensionTabIdentifier(number);
        RefPtr tab = identifier ? context.getTab(*identifier) : nullptr;
        if (!tab || !tab->isOpen() || !tab->extensionHasAccess()) {
            completion(toWebExtensionError(apiName, nullString(), makeString("Invalid tab ID: "_s, number)));
            return std::nullopt;
        }
        if (!result.containsIf([&](auto& existing) { return existing.ptr() == tab.get(); }))
            result.append(tab.releaseNonNull());
    }
    return result;
}

static std::shared_ptr<BrowserTabRegistryHaiku> registryOf(WebExtensionContext& context)
{
    RefPtr controller = context.extensionController();
    return controller ? controller->nativeBrowserTabs() : nullptr;
}

void sendTabsBrowserCommandHaiku(WebExtensionContext& context, const String& method, Ref<JSON::Object>&& arguments, const Vector<Ref<WebExtensionTab>>& tabs,
    const WebExtensionWindow* window, const String& apiName, Completion&& completion)
{
    BMessage message(B_WEBKIT_BROWSER_COMMAND);
    bool complete = message.AddUInt32("command", B_WEBKIT_BROWSER_TABS) == B_OK
        && message.AddString("method", makeUTF8CString(method).legacyCStringPointer()) == B_OK
        && message.AddString("arguments", makeUTF8CString(arguments->toJSONString()).legacyCStringPointer()) == B_OK;
    for (auto& tab : tabs)
        complete = complete && context.addNativeBrowserCommandTab(message, tab);
    // The window of the tabs, unless one is given.
    RefPtr target = window;
    if (!target && !tabs.isEmpty())
        target = tabs.first()->window();
    if (complete && target)
        complete = context.addNativeBrowserCommandWindow(message, *target);
    if (!complete) {
        completion(toWebExtensionError(apiName, nullString(), "the tab is not available in the browser"_s));
        return;
    }
    context.sendNativeBrowserQueryHaiku(WTF::move(message), apiName, WTF::move(completion));
}

// Firefox's tabs.hide(): tabs the browser keeps out of its tab strip. Not the
// active tab, a pinned one or one that captures; the answer lists those hidden.
static void hideTabs(WebExtensionContext& context, bool hide, const JSON::Object& arguments, Completion&& completion)
{
    auto apiName = hide ? "tabs.hide()"_s : "tabs.show()"_s;
    if (!context.hasPermission("tabHide"_s)) {
        completion(toWebExtensionError(apiName, nullString(), "the extension has no tabHide permission"_s));
        return;
    }
    auto requested = tabsFromJSON(context, arguments, apiName, completion);
    if (!requested)
        return;
    auto registry = registryOf(context);
    Vector<Ref<WebExtensionTab>> tabs;
    for (auto& tab : *requested) {
        RefPtr page = tab->nativePage();
        auto* extras = page && registry ? registry->extrasIfExists(page->identifier()) : nullptr;
        bool hidden = extras && extras->hidden;
        if (hide && (hidden || tab->isActive() || tab->isPinned() || page->isCapturingAudio() || page->isCapturingVideo()))
            continue;
        if (!hide && !hidden)
            continue;
        tabs.append(tab);
    }
    if (tabs.isEmpty()) {
        completion(hide ? String { "[]"_s } : String { });
        return;
    }
    // One command per window: the browser hides a window's tabs together.
    struct Batch {
        RefPtr<WebExtensionWindow> window;
        Vector<Ref<WebExtensionTab>> tabs;
    };
    Vector<Batch> batches;
    for (auto& tab : tabs) {
        RefPtr window = tab->window();
        auto index = batches.findIf([&](auto& batch) { return batch.window == window; });
        if (index == notFound)
            batches.append({ window, { tab } });
        else
            batches[index].tabs.append(tab);
    }
    auto hiddenTabs = Box<Ref<JSON::Array>>::create(JSON::Array::create());
    auto remaining = Box<size_t>::create(batches.size());
    auto shared = Box<Completion>::create(WTF::move(completion));
    for (auto& batch : batches) {
        sendTabsBrowserCommandHaiku(context, hide ? "hide"_s : "show"_s, JSON::Object::create(), batch.tabs, batch.window.get(), apiName,
            [protectedContext = Ref { context }, registry, tabs = batch.tabs, hide, hiddenTabs, remaining, shared](std::expected<String, WebExtensionError>&& result) mutable {
                if (!result) {
                    if (*shared)
                        (*shared)(makeUnexpected(result.error()));
                    return;
                }
                // The views the browser hid (hide), by index; all of them (show).
                Vector<size_t> changed;
                if (hide) {
                    RefPtr answer = JSON::Value::parseJSON(*result);
                    RefPtr object = answer ? answer->asObject() : nullptr;
                    RefPtr indexes = object ? object->getArray("hidden"_s) : nullptr;
                    for (size_t i = 0; indexes && i < indexes->length(); ++i) {
                        if (auto index = indexes->get(i)->asInteger(); index && *index >= 0 && static_cast<size_t>(*index) < tabs.size())
                            changed.append(*index);
                    }
                } else {
                    for (size_t i = 0; i < tabs.size(); ++i)
                        changed.append(i);
                }
                for (auto index : changed) {
                    auto& tab = tabs[index];
                    RefPtr page = tab->nativePage();
                    if (!page || !registry)
                        continue;
                    auto& extras = registry->extras(page->identifier());
                    if (extras.hidden != hide) {
                        extras.hidden = hide;
                        registry->tabDidChange(page->identifier(), BrowserTabRegistryHaiku::TabChangeHidden);
                    }
                    if (hide)
                        (*hiddenTabs)->pushDouble(toWebAPI(tab->identifier()));
                }
                if (--*remaining || !*shared)
                    return;
                (*shared)(hide ? (*hiddenTabs)->toJSONString() : String { });
            });
    }
}

// The successors the browser selects when a shown tab closes (Firefox's
// successorTabId), for the tabs whose successor changed.
static void sendSuccessors(WebExtensionContext& context, const Vector<Ref<WebExtensionTab>>& tabs, const String& apiName, Completion&& completion)
{
    auto registry = registryOf(context);
    if (!registry || tabs.isEmpty()) {
        completion(String { });
        return;
    }
    // Grouped by window, as the browser keeps successors per window.
    HashMap<RefPtr<WebExtensionWindow>, Vector<Ref<WebExtensionTab>>> batches;
    for (auto& tab : tabs) {
        RefPtr window = tab->window();
        if (window)
            batches.ensure(window, [] { return Vector<Ref<WebExtensionTab>> { }; }).iterator->value.append(tab);
    }
    auto remaining = Box<size_t>::create(batches.size());
    auto shared = Box<Completion>::create(WTF::move(completion));
    if (batches.isEmpty()) {
        (*shared)(String { });
        return;
    }
    for (auto& [window, windowTabs] : batches) {
        BMessage message(B_WEBKIT_BROWSER_COMMAND);
        bool complete = message.AddUInt32("command", B_WEBKIT_BROWSER_TABS) == B_OK && message.AddString("method", "successors") == B_OK
            && message.AddString("arguments", "{}") == B_OK && context.addNativeBrowserCommandWindow(message, *window);
        for (auto& tab : windowTabs) {
            RefPtr page = tab->nativePage();
            auto* extras = page ? registry->extrasIfExists(page->identifier()) : nullptr;
            RefPtr successor = extras && extras->successor ? context.getTab(*extras->successor) : nullptr;
            complete = complete && context.addNativeBrowserCommandTab(message, tab);
            if (successor && successor->window() == window)
                complete = complete && context.addNativeBrowserCommandTab(message, *successor, "successor", "successor_page_identifier");
            else
                complete = complete && message.AddMessenger("successor", BMessenger { }) == B_OK && message.AddUInt64("successor_page_identifier", 0) == B_OK;
        }
        if (!complete) {
            if (*shared)
                (*shared)(toWebExtensionError(apiName, nullString(), "the tab is not available in the browser"_s));
            return;
        }
        context.sendNativeBrowserQueryHaiku(WTF::move(message), apiName, [remaining, shared](std::expected<String, WebExtensionError>&& result) {
            if (!*shared)
                return;
            if (!result) {
                (*shared)(makeUnexpected(result.error()));
                return;
            }
            if (!--*remaining)
                (*shared)(String { });
        });
    }
}

void setTabSuccessorHaiku(WebExtensionContext& context, WebExtensionTab& tab, std::optional<WebPageProxyIdentifier> successor, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completion)
{
    auto registry = registryOf(context);
    RefPtr page = tab.nativePage();
    if (!registry || !page) {
        completion(toWebExtensionError("tabs.update()"_s, nullString(), "tab not found"_s));
        return;
    }
    registry->extras(page->identifier()).successor = successor;
    sendSuccessors(context, { Ref { tab } }, "tabs.update()"_s, [completion = WTF::move(completion)](std::expected<String, WebExtensionError>&& result) mutable {
        // A browser without successors still keeps them for Tab.successorTabId.
        UNUSED_PARAM(result);
        completion({ });
    });
}

void setTabAutoDiscardableHaiku(WebExtensionContext& context, WebExtensionTab& tab, bool value, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completion)
{
    auto registry = registryOf(context);
    RefPtr page = tab.nativePage();
    if (!registry || !page) {
        completion(toWebExtensionError("tabs.update()"_s, nullString(), "tab not found"_s));
        return;
    }
    auto& extras = registry->extras(page->identifier());
    if (extras.autoDiscardable != value) {
        extras.autoDiscardable = value;
        registry->tabDidChange(page->identifier(), BrowserTabRegistryHaiku::TabChangeAutoDiscardable);
    }
    Ref arguments = JSON::Object::create();
    arguments->setBoolean("value"_s, value);
    sendTabsBrowserCommandHaiku(context, "autoDiscardable"_s, WTF::move(arguments), { Ref { tab } }, nullptr, "tabs.update()"_s,
        [completion = WTF::move(completion)](std::expected<String, WebExtensionError>&& result) mutable {
            if (!result) {
                completion(makeUnexpected(result.error()));
                return;
            }
            completion({ });
        });
}

// Firefox's tabs.moveInSuccession(tabIds, tabId, {append, insert}).
static void moveInSuccession(WebExtensionContext& context, const JSON::Object& arguments, Completion&& completion)
{
    static constexpr auto apiName = "tabs.moveInSuccession()"_s;
    auto registry = registryOf(context);
    auto moved = tabsFromJSON(context, arguments, apiName, completion);
    if (!moved || !registry)
        return;
    RefPtr<WebExtensionTab> anchor;
    if (auto number = arguments.getDouble("tabId"_s); number && *number != -1) {
        auto identifier = toWebExtensionTabIdentifier(*number);
        anchor = identifier ? context.getTab(*identifier) : nullptr;
        if (!anchor || !anchor->isOpen()) {
            completion(toWebExtensionError(apiName, nullString(), makeString("Invalid tab ID: "_s, *number)));
            return;
        }
    }
    RefPtr options = arguments.getObject("options"_s);
    bool append = options && options->getBoolean("append"_s).value_or(false);
    bool insert = options && options->getBoolean("insert"_s).value_or(false);

    auto pageOf = [](WebExtensionTab& tab) -> std::optional<WebPageProxyIdentifier> {
        RefPtr page = tab.nativePage();
        return page ? std::optional { page->identifier() } : std::nullopt;
    };
    Vector<WebPageProxyIdentifier> pages;
    for (auto& tab : *moved) {
        if (auto page = pageOf(tab); page && (!anchor || page != pageOf(*anchor)))
            pages.append(*page);
    }
    if (pages.isEmpty()) {
        completion(String { });
        return;
    }
    // Every tab whose successor changes, to tell the browser.
    HashSet<WebPageProxyIdentifier> changed;
    auto setSuccessor = [&](WebPageProxyIdentifier page, std::optional<WebPageProxyIdentifier> successor) {
        auto& extras = registry->extras(page);
        if (extras.successor != successor) {
            extras.successor = successor;
            changed.add(page);
        }
    };
    // Take the tabs out of their current succession: whatever preceded one
    // now precedes its successor.
    HashSet<WebPageProxyIdentifier> movedSet;
    for (auto page : pages)
        movedSet.add(page);
    for (Ref window : context.openWindows()) {
        for (Ref tab : window->tabs()) {
            auto page = pageOf(tab);
            if (!page || movedSet.contains(*page))
                continue;
            auto successor = registry->extras(*page).successor;
            while (successor && movedSet.contains(*successor))
                successor = registry->extras(*successor).successor;
            setSuccessor(*page, successor);
        }
    }
    // The chain of the moved tabs.
    for (size_t i = 0; i + 1 < pages.size(); ++i)
        setSuccessor(pages[i], pages[i + 1]);
    auto anchorPage = anchor ? pageOf(*anchor) : std::nullopt;
    if (!append) {
        // Before tabId: the last moved tab leads to it; with insert, what led
        // to tabId leads to the first moved tab.
        if (insert && anchorPage) {
            for (Ref window : context.openWindows()) {
                for (Ref tab : window->tabs()) {
                    auto page = pageOf(tab);
                    if (page && !movedSet.contains(*page) && registry->extras(*page).successor == anchorPage)
                        setSuccessor(*page, pages.first());
                }
            }
        }
        setSuccessor(pages.last(), anchorPage);
    } else {
        // After tabId: it leads to the first moved tab; with insert, the last
        // one leads to what followed tabId.
        std::optional<WebPageProxyIdentifier> next;
        if (anchorPage) {
            next = registry->extras(*anchorPage).successor;
            setSuccessor(*anchorPage, pages.first());
        }
        setSuccessor(pages.last(), insert ? next : std::nullopt);
    }
    Vector<Ref<WebExtensionTab>> tabs;
    for (auto page : changed) {
        if (RefPtr tab = context.getTab(page))
            tabs.append(tab.releaseNonNull());
    }
    sendSuccessors(context, tabs, apiName, [completion = WTF::move(completion)](std::expected<String, WebExtensionError>&&) mutable {
        completion(String { });
    });
}

static WebExtensionTab::ImageFormat imageFormatFromJSON(const JSON::Object* options, uint8_t& quality)
{
    quality = 92;
    if (!options)
        return WebExtensionTab::ImageFormat::PNG;
    if (auto value = options->getDouble("quality"_s))
        quality = static_cast<uint8_t>(std::clamp(*value, 0.0, 100.0));
    return options->getString("format"_s) == "jpeg"_s ? WebExtensionTab::ImageFormat::JPEG : WebExtensionTab::ImageFormat::PNG;
}

// A picture of any tab, shown or not: the page painted again by its web
// process (Firefox's tabs.captureTab(), and captureVisibleTab() with rect or
// scale). rect is in CSS pixels of the document; scale defaults to the
// screen's.
static void captureTab(WebExtensionContext& context, WebExtensionTab& tab, const JSON::Object* options, const String& apiName, Completion&& completion)
{
    RefPtr page = tab.nativePage();
    if (!page || tab.isDiscarded() || !page->hasRunningProcess()) {
        completion(toWebExtensionError(apiName, nullString(), "the tab is not loaded"_s));
        return;
    }
    if (!tab.extensionHasPermission()) {
        completion(toWebExtensionError(apiName, nullString(), "either the 'activeTab' permission or granted host permissions for the tab's website are required"_s));
        return;
    }
    uint8_t quality;
    auto format = imageFormatFromJSON(options, quality);
    std::optional<double> scale = options ? options->getDouble("scale"_s) : std::nullopt;
    if (scale && (!std::isfinite(*scale) || *scale <= 0 || *scale > 8)) {
        completion(toWebExtensionError(apiName, "scale"_s, "it must be a positive number"_s));
        return;
    }
    RefPtr rectObject = options ? options->getObject("rect"_s) : nullptr;
    WebCore::IntRect rect;
    if (rectObject) {
        auto x = rectObject->getDouble("x"_s), y = rectObject->getDouble("y"_s), width = rectObject->getDouble("width"_s), height = rectObject->getDouble("height"_s);
        if (!x || !y || !width || !height || *width < 1 || *height < 1 || *width > 32768 || *height > 32768) {
            completion(toWebExtensionError(apiName, "rect"_s, "x, y, width and height are expected"_s));
            return;
        }
        rect = WebCore::IntRect(static_cast<int>(*x), static_cast<int>(*y), static_cast<int>(std::ceil(*width)), static_cast<int>(std::ceil(*height)));
    }
    auto snapshot = [page, format, quality, apiName](WebCore::IntRect rect, std::optional<double> scale, Completion&& completion) {
        SnapshotOptions snapshotOptions { SnapshotOption::ExcludeSelectionHighlighting };
        WebCore::IntSize bitmapSize;
        if (rect.isEmpty())
            snapshotOptions.add(SnapshotOption::VisibleContentRect);
        else if (scale)
            bitmapSize = WebCore::IntSize(std::max(1, static_cast<int>(std::lround(rect.width() * *scale))), std::max(1, static_cast<int>(std::lround(rect.height() * *scale))));
        if (bitmapSize.area() > 16384 * 16384) {
            completion(toWebExtensionError(apiName, nullString(), "the picture is too large"_s));
            return;
        }
        page->takeSnapshotLegacy(rect, bitmapSize, snapshotOptions, [format, quality, apiName, completion = WTF::move(completion)](std::optional<WebCore::ShareableBitmap::Handle>&& handle) mutable {
            RefPtr bitmap = handle ? WebCore::ShareableBitmap::create(WTF::move(*handle), WebCore::SharedMemory::Protection::ReadOnly) : nullptr;
            auto encoded = [completion = WTF::move(completion)](std::expected<URL, WebExtensionError>&& result) mutable {
                if (!result) {
                    completion(makeUnexpected(result.error()));
                    return;
                }
                completion(JSON::Value::create(result->string())->toJSONString());
            };
            if (!bitmap) {
                encoded(toWebExtensionError(apiName, nullString(), "the tab could not be painted"_s));
                return;
            }
#if PLATFORM(HAIKU)
            // B_RGBA32: BGRA in memory.
            auto size = bitmap->size();
            auto span = bitmap->span();
            Vector<uint8_t> pixels(span);
            encodeCapturedTabHaiku(WTF::move(pixels), size.width(), size.height(), bitmap->bytesPerRow(), false, format, quality, WTF::move(encoded));
#else
            auto image = bitmap->createPlatformImage(WebCore::BackingStoreCopy::DontCopyBackingStore);
            SkPixmap pixmap;
            if (!image || !image->peekPixels(&pixmap) || (pixmap.colorType() != kRGBA_8888_SkColorType && pixmap.colorType() != kBGRA_8888_SkColorType)) {
                encoded(toWebExtensionError(apiName, nullString(), "the tab could not be painted"_s));
                return;
            }
            Vector<uint8_t> pixels(pixmap.computeByteSize());
            std::memcpy(pixels.mutableSpan().data(), pixmap.addr(), pixels.size());
            encodeCapturedTabHaiku(WTF::move(pixels), pixmap.width(), pixmap.height(), pixmap.rowBytes(), pixmap.colorType() == kRGBA_8888_SkColorType, format, quality, WTF::move(encoded));
#endif
        });
    };
    if (!rect.isEmpty() || !scale) {
        snapshot(rect, scale, WTF::move(completion));
        return;
    }
    // A scale without rect: the visible part of the document, in CSS pixels.
    auto source = IPC::TransferString::create(String { "[scrollX, scrollY, innerWidth, innerHeight].map(Math.round).join(',')"_s });
    if (!source) {
        completion(toWebExtensionError(apiName, nullString(), "out of memory"_s));
        return;
    }
    RunJavaScriptParameters parameters { WTF::move(*source), JSC::SourceTaintedOrigin::Untainted, URL { },
        WebCore::RunAsAsyncFunction::No, std::nullopt, WebCore::ForceUserGesture::No, WebCore::RemoveTransientActivation::No };
    Ref world = API::ContentWorld::createNamelessWorld({ ContentWorldOption::DisableLegacyBuiltinOverrides });
    page->runJavaScriptInFrameInScriptWorld(WTF::move(parameters), std::nullopt, world, true, [snapshot = WTF::move(snapshot), scale, completion = WTF::move(completion)](auto&& result) mutable {
        String text;
        if (result) {
            auto root = result->map().find(result->root());
            if (root != result->map().end()) {
                if (auto* string = std::get_if<String>(&root->value))
                    text = *string;
            }
        }
        auto parts = text.split(',');
        WebCore::IntRect visible;
        if (parts.size() == 4)
            visible = WebCore::IntRect(parseInteger<int>(parts[0]).value_or(0), parseInteger<int>(parts[1]).value_or(0), parseInteger<int>(parts[2]).value_or(0), parseInteger<int>(parts[3]).value_or(0));
        snapshot(visible, visible.isEmpty() ? std::nullopt : scale, WTF::move(completion));
    });
}

// The script of find.find() and find.highlightResults(), run in a world of
// its own: the matches of the query in the text the page shows, in document
// order across text nodes (Firefox's rangeData and rectData). With
// SELECT >= 0, the match of that index is selected and, unless NOSCROLL,
// scrolled to.
static constexpr auto findScriptHaiku = R"JS((() => {
const query = QUERY, caseSensitive = CASE, entireWord = WORD, matchDiacritics = DIACRITICS, select = SELECT, noScroll = NOSCROLL, wantRanges = RANGES, wantRects = RECTS;
const fold = c => { let s = c; if (!matchDiacritics) s = s.normalize('NFD').replace(/[\u0300-\u036f]/g, ''); return caseSensitive ? s : s.toLowerCase(); };
const skip = new Set(['SCRIPT', 'STYLE', 'NOSCRIPT', 'TEMPLATE', 'TEXTAREA']);
const visible = new Map();
const shown = element => {
  if (!element) return false;
  if (visible.has(element)) return visible.get(element);
  let result = !skip.has(element.tagName) && (element.checkVisibility ? element.checkVisibility({ visibilityProperty: true }) : true);
  visible.set(element, result);
  return result;
};
const nodes = [], text = [], map = [];
const root = document.body || document.documentElement;
if (!root) return JSON.stringify({ count: 0 });
const walker = document.createTreeWalker(root, NodeFilter.SHOW_TEXT);
for (let node = walker.nextNode(); node; node = walker.nextNode()) {
  if (!shown(node.parentElement)) continue;
  const index = nodes.length;
  nodes.push(node);
  const data = node.data;
  for (let offset = 0; offset < data.length; offset++) {
    const folded = fold(data[offset]);
    for (const c of folded) { text.push(c); map.push([index, offset]); }
  }
}
const haystack = text.join(''), needle = [...query].map(fold).join('');
const word = /[\p{L}\p{N}_]/u;
const matches = [];
if (needle.length) {
  for (let at = haystack.indexOf(needle); at >= 0 && matches.length < 1000; at = haystack.indexOf(needle, at + 1)) {
    if (entireWord && ((at > 0 && word.test(haystack[at - 1])) || (at + needle.length < haystack.length && word.test(haystack[at + needle.length])))) continue;
    const start = map[at], end = map[at + needle.length - 1];
    matches.push({ startNode: start[0], startOffset: start[1], endNode: end[0], endOffset: end[1] + 1 });
  }
}
const rangeOf = m => { const r = document.createRange(); r.setStart(nodes[m.startNode], m.startOffset); r.setEnd(nodes[m.endNode], m.endOffset); return r; };
const result = { count: matches.length };
if (wantRanges) result.rangeData = matches.map(m => ({ framePos: 0, startTextNodePos: m.startNode, startOffset: m.startOffset, endTextNodePos: m.endNode, endOffset: m.endOffset, text: rangeOf(m).toString() }));
if (wantRects) result.rectData = matches.map(m => { const r = rangeOf(m); const rects = [...r.getClientRects()]; return { rectsAndTexts: { rectList: rects.map(x => ({ top: x.top, left: x.left, bottom: x.bottom, right: x.right })), textList: rects.map(() => r.toString()) }, text: r.toString() }; });
if (select >= 0) {
  if (select >= matches.length) return JSON.stringify({ error: 'index' });
  const range = rangeOf(matches[select]);
  const selection = getSelection();
  selection.removeAllRanges();
  selection.addRange(range);
  if (!noScroll) { const element = range.startContainer.parentElement; if (element) element.scrollIntoView({ block: 'center', inline: 'nearest' }); }
}
return JSON.stringify(result);
})())JS"_s;

// The last find.find() of each tab, for highlightResults().
struct FindQueryHaiku {
    String query;
    bool caseSensitive { false }, entireWord { false }, matchDiacritics { false };
};
static HashMap<WebPageProxyIdentifier, FindQueryHaiku>& findQueriesHaiku()
{
    static NeverDestroyed<HashMap<WebPageProxyIdentifier, FindQueryHaiku>> queries;
    return queries;
}

static void runFindScript(WebPageProxy& page, const FindQueryHaiku& query, int select, bool noScroll, bool ranges, bool rects, const String& apiName, Completion&& completion)
{
    auto quote = [](const String& text) { return JSON::Value::create(text)->toJSONString(); };
    auto flag = [](bool value) { return value ? "true"_s : "false"_s; };
    String script = String { findScriptHaiku };
    auto put = [&](ASCIILiteral name, const String& value) { script = makeStringByReplacingAll(script, StringView { name }, StringView { value }); };
    put("CASE"_s, flag(query.caseSensitive));
    put("WORD"_s, flag(query.entireWord));
    put("DIACRITICS"_s, flag(query.matchDiacritics));
    put("SELECT"_s, String::number(select));
    put("NOSCROLL"_s, flag(noScroll));
    put("RANGES"_s, flag(ranges));
    put("RECTS"_s, flag(rects));
    // Last: the query may contain the other names.
    put("QUERY"_s, quote(query.query));
    auto source = IPC::TransferString::create(WTF::move(script));
    if (!source) {
        completion(toWebExtensionError(apiName, nullString(), "out of memory"_s));
        return;
    }
    RunJavaScriptParameters parameters { WTF::move(*source), JSC::SourceTaintedOrigin::Untainted, URL { },
        WebCore::RunAsAsyncFunction::No, std::nullopt, WebCore::ForceUserGesture::No, WebCore::RemoveTransientActivation::No };
    Ref world = API::ContentWorld::createNamelessWorld({ ContentWorldOption::DisableLegacyBuiltinOverrides });
    page.runJavaScriptInFrameInScriptWorld(WTF::move(parameters), std::nullopt, world, true, [apiName, completion = WTF::move(completion)](auto&& result) mutable {
        String json;
        if (result) {
            auto root = result->map().find(result->root());
            if (root != result->map().end()) {
                if (auto* string = std::get_if<String>(&root->value))
                    json = *string;
            }
        }
        if (json.isEmpty()) {
            completion(toWebExtensionError(apiName, nullString(), "the page could not be searched"_s));
            return;
        }
        completion(WTF::move(json));
    });
}

static void find(WebExtensionContext& context, const String& method, const JSON::Object& arguments, Completion&& completion)
{
    auto apiName = makeString("find."_s, method, "()"_s);
    if (!context.hasPermission("find"_s)) {
        completion(toWebExtensionError(apiName, nullString(), "the extension has no find permission"_s));
        return;
    }
    RefPtr options = arguments.getObject("options"_s);
    Ref none = JSON::Object::create();
    const JSON::Object& settings = options ? *options : none.get();
    RefPtr tab = tabOrActiveTab(context, settings);
    RefPtr page = tab ? tab->nativePage() : nullptr;
    if (!tab || !page) {
        completion(toWebExtensionError(apiName, nullString(), "tab not found"_s));
        return;
    }
    auto identifier = page->identifier();
    if (method == "find"_s) {
        FindQueryHaiku query;
        query.query = arguments.getString("queryphrase"_s);
        if (query.query.isNull()) {
            completion(toWebExtensionError(apiName, "queryphrase"_s, "a string is expected"_s));
            return;
        }
        query.caseSensitive = settings.getBoolean("caseSensitive"_s).value_or(false);
        query.entireWord = settings.getBoolean("entireWord"_s).value_or(false);
        query.matchDiacritics = settings.getBoolean("matchDiacritics"_s).value_or(false);
        // Forget the queries of closed tabs as they pile up.
        if (findQueriesHaiku().size() >= 64) {
            findQueriesHaiku().removeIf([&](auto& entry) { return !context.getTab(entry.key); });
        }
        findQueriesHaiku().set(identifier, query);
        runFindScript(*page, query, -1, true, settings.getBoolean("includeRangeData"_s).value_or(false), settings.getBoolean("includeRectData"_s).value_or(false), apiName, WTF::move(completion));
        return;
    }
    if (method == "highlightResults"_s) {
        auto entry = findQueriesHaiku().find(identifier);
        if (entry == findQueriesHaiku().end()) {
            completion(toWebExtensionError(apiName, nullString(), "find.find() has not been called for this tab"_s));
            return;
        }
        auto query = entry->value;
        // Every match marked as the find bar marks them.
        OptionSet<FindOptions> findOptions { FindOptions::ShowHighlight, FindOptions::DoNotSetSelection, FindOptions::NoIndexChange };
        if (!query.caseSensitive)
            findOptions.add(FindOptions::CaseInsensitive);
        if (query.entireWord)
            findOptions.add({ FindOptions::AtWordStarts, FindOptions::AtWordEnds });
        page->findString(query.query, findOptions, 1000);
        auto rangeIndex = settings.getInteger("rangeIndex"_s);
        if (!rangeIndex) {
            completion(String { });
            return;
        }
        if (*rangeIndex < 0) {
            completion(toWebExtensionError(apiName, "rangeIndex"_s, "it must not be negative"_s));
            return;
        }
        runFindScript(*page, query, *rangeIndex, settings.getBoolean("noScroll"_s).value_or(false), false, false, apiName, [apiName, completion = WTF::move(completion)](std::expected<String, WebExtensionError>&& result) mutable {
            if (!result) {
                completion(makeUnexpected(result.error()));
                return;
            }
            if (result->contains("\"error\""_s)) {
                completion(toWebExtensionError(apiName, "rangeIndex"_s, "it is greater than the number of results"_s));
                return;
            }
            completion(String { });
        });
        return;
    }
    if (method == "removeHighlighting"_s) {
        page->hideFindUI();
        completion(String { });
        return;
    }
    completion(toWebExtensionError(apiName, nullString(), "it is not implemented"_s));
}

// The tab whose tiling (Chrome's split view) has this identifier.
static RefPtr<WebExtensionTab> tabOfSplitView(WebExtensionContext& context, int32_t splitView)
{
    auto registry = registryOf(context);
    if (!registry || splitView < 0)
        return nullptr;
    for (Ref window : context.openWindows()) {
        for (Ref tab : window->tabs()) {
            RefPtr page = tab->nativePage();
            auto* extras = page ? registry->extrasIfExists(page->identifier()) : nullptr;
            if (extras && extras->splitView == splitView)
                return tab.ptr();
        }
    }
    return nullptr;
}

void webExtensionTabsExtraHaiku(WebExtensionContext& context, const String& requestedMethod, const String& argumentsJSON, Completion&& completion)
{
    RefPtr parsed = JSON::Value::parseJSON(argumentsJSON);
    RefPtr arguments = parsed ? parsed->asObject() : nullptr;
    if (!arguments) {
        completion(toWebExtensionError(makeString(requestedMethod, "()"_s), nullString(), "the arguments are not an object"_s));
        return;
    }
    if (requestedMethod.startsWith("find."_s)) {
        find(context, requestedMethod.substring(5), *arguments, WTF::move(completion));
        return;
    }
    if (!requestedMethod.startsWith("tabs."_s)) {
        completion(toWebExtensionError(makeString(requestedMethod, "()"_s), nullString(), "it is not implemented"_s));
        return;
    }
    auto method = requestedMethod.substring(5);
    auto apiName = makeString(requestedMethod, "()"_s);

    if (method == "hide"_s || method == "show"_s) {
        hideTabs(context, method == "hide"_s, *arguments, WTF::move(completion));
        return;
    }
    if (method == "moveInSuccession"_s) {
        moveInSuccession(context, *arguments, WTF::move(completion));
        return;
    }
    if (method == "warmup"_s) {
        // Summit keeps a tab's page ready; nothing to prepare.
        completion(String { });
        return;
    }
    if (method == "captureTab"_s || method == "captureVisibleTab"_s) {
        RefPtr<WebExtensionTab> tab;
        if (method == "captureVisibleTab"_s) {
            RefPtr<WebExtensionWindow> window;
            if (auto number = arguments->getDouble("windowId"_s)) {
                auto identifier = toWebExtensionWindowIdentifier(*number);
                window = identifier ? context.getWindow(*identifier) : nullptr;
            } else
                window = context.frontmostWindow();
            tab = window ? window->activeTab() : nullptr;
        } else
            tab = tabOrActiveTab(context, *arguments);
        if (!tab) {
            completion(toWebExtensionError(apiName, nullString(), "tab not found"_s));
            return;
        }
        captureTab(context, *tab, arguments->getObject("options"_s).get(), apiName, WTF::move(completion));
        return;
    }
    if (method == "print"_s || method == "printPreview"_s || method == "saveAsPDF"_s) {
        RefPtr tab = tabOrActiveTab(context, *arguments);
        if (!tab) {
            completion(toWebExtensionError(apiName, nullString(), "tab not found"_s));
            return;
        }
        Ref command = JSON::Object::create();
        if (RefPtr settings = arguments->getObject("pageSettings"_s))
            command->setObject("pageSettings"_s, settings.releaseNonNull());
        sendTabsBrowserCommandHaiku(context, method, WTF::move(command), { tab.releaseNonNull() }, nullptr, apiName,
            [method, completion = WTF::move(completion)](std::expected<String, WebExtensionError>&& result) mutable {
                if (!result) {
                    completion(makeUnexpected(result.error()));
                    return;
                }
                if (method != "saveAsPDF"_s) {
                    completion(String { });
                    return;
                }
                RefPtr answer = JSON::Value::parseJSON(*result);
                RefPtr object = answer ? answer->asObject() : nullptr;
                auto status = object ? object->getString("status"_s) : String { };
                completion(JSON::Value::create(status.isEmpty() ? "saved"_s : status)->toJSONString());
            });
        return;
    }
    if (method == "createSplit"_s) {
        auto tabs = tabsFromJSON(context, *arguments, apiName, completion);
        if (!tabs)
            return;
        if (tabs->size() != 2) {
            completion(toWebExtensionError(apiName, "tabIds"_s, "exactly two tabs are expected"_s));
            return;
        }
        auto registry = registryOf(context);
        for (auto& tab : *tabs) {
            RefPtr page = tab->nativePage();
            auto* extras = page && registry ? registry->extrasIfExists(page->identifier()) : nullptr;
            if (extras && extras->splitView >= 0) {
                completion(toWebExtensionError(apiName, nullString(), "a tab is already in a split view"_s));
                return;
            }
        }
        if (tabs->at(0)->window() != tabs->at(1)->window() || tabs->at(0)->isPinned() != tabs->at(1)->isPinned()) {
            completion(toWebExtensionError(apiName, nullString(), "the tabs must be in the same window, and both pinned or not"_s));
            return;
        }
        sendTabsBrowserCommandHaiku(context, "split"_s, JSON::Object::create(), *tabs, nullptr, apiName,
            [apiName, completion = WTF::move(completion)](std::expected<String, WebExtensionError>&& result) mutable {
                if (!result) {
                    completion(makeUnexpected(result.error()));
                    return;
                }
                RefPtr answer = JSON::Value::parseJSON(*result);
                RefPtr object = answer ? answer->asObject() : nullptr;
                auto identifier = object ? object->getInteger("splitViewId"_s) : std::nullopt;
                if (!identifier) {
                    completion(toWebExtensionError(apiName, nullString(), "the browser did not report the split view"_s));
                    return;
                }
                completion(String::number(*identifier));
            });
        return;
    }
    if (method == "unsplit"_s) {
        auto identifier = arguments->getInteger("splitViewId"_s);
        RefPtr tab = identifier ? tabOfSplitView(context, *identifier) : nullptr;
        if (!tab) {
            completion(toWebExtensionError(apiName, nullString(), makeString("No split view with id: "_s, identifier.value_or(-1))));
            return;
        }
        Ref command = JSON::Object::create();
        command->setInteger("splitViewId"_s, *identifier);
        sendTabsBrowserCommandHaiku(context, "unsplit"_s, WTF::move(command), { tab.releaseNonNull() }, nullptr, apiName,
            [completion = WTF::move(completion)](std::expected<String, WebExtensionError>&& result) mutable {
                if (!result) {
                    completion(makeUnexpected(result.error()));
                    return;
                }
                completion(String { });
            });
        return;
    }
    if (method == "getZoomSettings"_s || method == "setZoomSettings"_s) {
        RefPtr tab = tabOrActiveTab(context, *arguments);
        RefPtr page = tab ? tab->nativePage() : nullptr;
        auto registry = registryOf(context);
        if (!tab || !page || !registry) {
            completion(toWebExtensionError(apiName, nullString(), "tab not found"_s));
            return;
        }
        auto& extras = registry->extras(page->identifier());
        auto answer = [&] {
            Ref settings = JSON::Object::create();
            settings->setString("mode"_s, extras.zoomMode.isEmpty() ? "automatic"_s : extras.zoomMode);
            settings->setString("scope"_s, extras.zoomScope.isEmpty() ? (extras.zoomMode == "manual"_s || extras.zoomMode == "disabled"_s ? "per-tab"_s : "per-origin"_s) : extras.zoomScope);
            settings->setDouble("defaultZoomFactor"_s, 1);
            return settings->toJSONString();
        };
        if (method == "getZoomSettings"_s) {
            completion(answer());
            return;
        }
        RefPtr settings = arguments->getObject("zoomSettings"_s);
        auto mode = settings ? settings->getString("mode"_s) : String { };
        auto scope = settings ? settings->getString("scope"_s) : String { };
        if (mode.isNull())
            mode = "automatic"_s;
        if (mode != "automatic"_s && mode != "manual"_s && mode != "disabled"_s) {
            completion(toWebExtensionError(apiName, "mode"_s, "it must be 'automatic', 'manual' or 'disabled'"_s));
            return;
        }
        if (scope.isNull())
            scope = mode == "automatic"_s ? "per-origin"_s : "per-tab"_s;
        if (scope != "per-origin"_s && scope != "per-tab"_s) {
            completion(toWebExtensionError(apiName, "scope"_s, "it must be 'per-origin' or 'per-tab'"_s));
            return;
        }
        // As in Chrome: manual and disabled zoom only per tab.
        if (mode != "automatic"_s && scope == "per-origin"_s) {
            completion(toWebExtensionError(apiName, "scope"_s, "'per-origin' is only allowed with mode 'automatic'"_s));
            return;
        }
        Ref command = JSON::Object::create();
        command->setString("mode"_s, mode);
        command->setString("scope"_s, scope);
        sendTabsBrowserCommandHaiku(context, "zoomSettings"_s, WTF::move(command), { *tab }, nullptr, apiName,
            [registry, page = page->identifier(), mode, scope, completion = WTF::move(completion)](std::expected<String, WebExtensionError>&& result) mutable {
                if (!result) {
                    completion(makeUnexpected(result.error()));
                    return;
                }
                auto& extras = registry->extras(page);
                extras.zoomMode = mode;
                extras.zoomScope = scope;
                completion(String { });
            });
        return;
    }
    completion(toWebExtensionError(apiName, nullString(), "it is not implemented"_s));
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
