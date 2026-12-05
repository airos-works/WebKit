/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "FrameInfoHaiku.h"
#include "WebExtensionContext.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "FrameTreeNodeData.h"
#include "WebExtensionFrameParameters.h"
#include "WebExtensionPermission.h"
#include "WebExtensionUtilities.h"
#include "WebFrameProxy.h"
#include "WebPageProxy.h"
#include "WebProcessProxy.h"

namespace WebKit {

// Traverse the process-provided tree in document order without recursive calls.
// Frame identifiers and parent relationships come from WebKit's frame metadata.
static Vector<WebExtensionFrameParameters> nativeFrameParameters(const FrameTreeNodeData& root, WebExtensionContext&, WebExtensionTab&, std::optional<WebExtensionFrameIdentifier> target = std::nullopt)
{
    struct PendingFrame {
        const FrameTreeNodeData* node;
        WebExtensionFrameIdentifier parentIdentifier;
        Markable<WTF::UUID> parentDocumentIdentifier;
    };
    Vector<PendingFrame> pending { { &root, WebExtensionFrameConstants::NoneIdentifier, { } } };
    Vector<WebExtensionFrameParameters> result;
    while (!pending.isEmpty()) {
        auto frame = pending.takeLast();
        auto& info = frame.node->info;
        auto identifier = frame.node == &root ? WebExtensionFrameConstants::MainFrameIdentifier : toWebExtensionFrameIdentifier(std::optional { info.frameID });
        auto documentIdentifier = info.documentID ? Markable<WTF::UUID> { info.documentID->object() } : Markable<WTF::UUID> { };
        if (!target || identifier == *target) {
            // As in Chrome and Firefox, webNavigation alone exposes frame
            // URLs; host permissions are not needed (#375).
            WebExtensionFrameParameters parameters {
                .errorOccurred = info.errorOccurred,
                .url = info.request.url(),
                .parentFrameIdentifier = frame.parentIdentifier,
                .frameIdentifier = target ? std::nullopt : std::optional { identifier },
                .documentIdentifier = documentIdentifier
            };
            parameters.parentDocumentIdentifier = frame.parentDocumentIdentifier;
            if (RefPtr frameProxy = WebFrameProxy::webFrame(info.frameID))
                parameters.processIdentifier = static_cast<int64_t>(frameProxy->process().processID());
            result.append(WTF::move(parameters));
            if (target)
                break;
        }
        for (size_t i = frame.node->children.size(); i; --i)
            pending.append({ &frame.node->children[i - 1], identifier, documentIdentifier });
    }
    return result;
}

void WebExtensionContext::webNavigationGetFrame(WebExtensionTabIdentifier tabIdentifier, WebExtensionFrameIdentifier frameIdentifier, CompletionHandler<void(std::expected<std::optional<WebExtensionFrameParameters>, WebExtensionError>&&)>&& completionHandler)
{
    if (!isLoaded() || !hasPermission(WebExtensionPermission::webNavigation())) {
        completionHandler(toWebExtensionError("webNavigation.getFrame()"_s, nullString(), "permission denied"_s));
        return;
    }
    RefPtr tab = getTab(tabIdentifier);
    RefPtr page = tab ? tab->nativePage() : nullptr;
    if (!page) {
        completionHandler(toWebExtensionError("webNavigation.getFrame()"_s, nullString(), "tab not found"_s));
        return;
    }
    page->getAllFrames([protectedThis = Ref { *this }, tab = tab.releaseNonNull(), page = Ref { *page }, frameIdentifier, completionHandler = WTF::move(completionHandler)](std::optional<FrameTreeNodeData>&& tree) mutable {
        if (!protectedThis->isLoaded() || !protectedThis->hasPermission(WebExtensionPermission::webNavigation())) {
            completionHandler(toWebExtensionError("webNavigation.getFrame()"_s, nullString(), "permission denied"_s));
            return;
        }
        if (!tab->extensionHasAccess() || protectedThis->getTab(tab->identifier()) != tab.ptr() || tab->nativePage() != page.ptr()) {
            completionHandler(toWebExtensionError("webNavigation.getFrame()"_s, nullString(), "tab not found"_s));
            return;
        }
        if (!tree || !frameTreeMatchesPageHaiku(*tree, page.get())) {
            completionHandler(toWebExtensionError("webNavigation.getFrame()"_s, nullString(), "main frame not found"_s));
            return;
        }
        auto frames = nativeFrameParameters(*tree, protectedThis, tab, frameIdentifier);
        if (frames.isEmpty())
            completionHandler(toWebExtensionError("webNavigation.getFrame()"_s, nullString(), "frame not found"_s));
        else
            completionHandler(std::optional { frames.takeLast() });
    });
}

void WebExtensionContext::webNavigationGetAllFrames(WebExtensionTabIdentifier tabIdentifier, CompletionHandler<void(std::expected<Vector<WebExtensionFrameParameters>, WebExtensionError>&&)>&& completionHandler)
{
    if (!isLoaded() || !hasPermission(WebExtensionPermission::webNavigation())) {
        completionHandler(toWebExtensionError("webNavigation.getAllFrames()"_s, nullString(), "permission denied"_s));
        return;
    }
    RefPtr tab = getTab(tabIdentifier);
    RefPtr page = tab ? tab->nativePage() : nullptr;
    if (!page) {
        completionHandler(toWebExtensionError("webNavigation.getAllFrames()"_s, nullString(), "tab not found"_s));
        return;
    }
    page->getAllFrames([protectedThis = Ref { *this }, tab = tab.releaseNonNull(), page = Ref { *page }, completionHandler = WTF::move(completionHandler)](std::optional<FrameTreeNodeData>&& tree) mutable {
        if (!protectedThis->isLoaded() || !protectedThis->hasPermission(WebExtensionPermission::webNavigation())) {
            completionHandler(toWebExtensionError("webNavigation.getAllFrames()"_s, nullString(), "permission denied"_s));
            return;
        }
        if (!tab->extensionHasAccess() || protectedThis->getTab(tab->identifier()) != tab.ptr() || tab->nativePage() != page.ptr()) {
            completionHandler(toWebExtensionError("webNavigation.getAllFrames()"_s, nullString(), "tab not found"_s));
            return;
        }
        if (!tree || !frameTreeMatchesPageHaiku(*tree, page.get())) {
            completionHandler(toWebExtensionError("webNavigation.getAllFrames()"_s, nullString(), "main frame not found"_s));
            return;
        }
        completionHandler(nativeFrameParameters(*tree, protectedThis, tab));
    });
}

void WebExtensionContext::webNavigationGetFrameByDocumentHaiku(String documentIdentifier, std::optional<WebExtensionTabIdentifier> tabIdentifier, std::optional<WebExtensionFrameIdentifier> frameIdentifier, CompletionHandler<void(std::expected<std::optional<WebExtensionFrameParameters>, WebExtensionError>&&)>&& completionHandler)
{
    static constexpr auto apiName = "webNavigation.getFrame()"_s;
    if (!isLoaded() || !hasPermission(WebExtensionPermission::webNavigation())) {
        completionHandler(toWebExtensionError(apiName, nullString(), "permission denied"_s));
        return;
    }
    auto document = WTF::UUID::parse(documentIdentifier);
    if (!document) {
        completionHandler(toWebExtensionError(apiName, nullString(), "invalid documentId"_s));
        return;
    }

    // The tabs to search: the one named, or every tab the extension may see.
    TabVector tabs;
    if (tabIdentifier) {
        RefPtr tab = getTab(*tabIdentifier);
        if (!tab || !tab->nativePage()) {
            completionHandler(toWebExtensionError(apiName, nullString(), "tab not found"_s));
            return;
        }
        tabs.append(tab.releaseNonNull());
    } else
        tabs = openTabs();

    // Ask every tab's page for its frame tree; the first frame showing the
    // document answers. Pages answer asynchronously, so count the replies.
    struct Search : RefCounted<Search> {
        CompletionHandler<void(std::expected<std::optional<WebExtensionFrameParameters>, WebExtensionError>&&)> completionHandler;
        size_t pending { 0 };
        void finish(std::optional<WebExtensionFrameParameters>&& frame)
        {
            if (completionHandler)
                completionHandler(WTF::move(frame));
        }
    };
    Ref search = adoptRef(*new Search);
    search->completionHandler = WTF::move(completionHandler);
    for (Ref tab : tabs) {
        if (tab->nativePage())
            ++search->pending;
    }
    if (!search->pending) {
        search->finish(std::nullopt);
        return;
    }
    for (Ref tab : tabs) {
        RefPtr page = tab->nativePage();
        if (!page)
            continue;
        page->getAllFrames([protectedThis = Ref { *this }, search, tab, page = Ref { *page }, document = *document, frameIdentifier](std::optional<FrameTreeNodeData>&& tree) mutable {
            --search->pending;
            if (search->completionHandler && tree && frameTreeMatchesPageHaiku(*tree, page.get()) && protectedThis->isLoaded()
                && tab->extensionHasAccess() && protectedThis->getTab(tab->identifier()) == tab.ptr() && tab->nativePage() == page.ptr()) {
                for (auto& frame : nativeFrameParameters(*tree, protectedThis, tab)) {
                    if (!frame.documentIdentifier || *frame.documentIdentifier != document)
                        continue;
                    if (frameIdentifier && frame.frameIdentifier != frameIdentifier)
                        continue;
                    // getFrame's details have no frameId (as for getFrame({tabId, frameId})).
                    frame.frameIdentifier = std::nullopt;
                    search->finish(WTF::move(frame));
                    return;
                }
            }
            if (!search->pending)
                search->finish(std::nullopt);
        });
    }
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
