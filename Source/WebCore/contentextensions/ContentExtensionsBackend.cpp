/*
 * Copyright (C) 2014-2025 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "ContentExtensionsBackend.h"

#if ENABLE(CONTENT_EXTENSIONS)

#include "Chrome.h"
#include "ChromeClient.h"
#include "CompiledContentExtension.h"
#include "ContentExtension.h"
#include "ContentExtensionsDebugging.h"
#include "ContentRuleListMatchedRule.h"
#include "ContentRuleListResults.h"
#include "DFABytecodeInterpreter.h"
#include "DocumentInlines.h"
#include "DocumentLoader.h"
#include "DocumentPage.h"
#include "ExtensionStyleSheets.h"
#include "FrameDestructionObserverInlines.h"
#include "LocalFrameInlines.h"
#include "LocalFrameLoaderClient.h"
#include "RegistrableDomain.h"
#include "ResourceLoadInfo.h"
#include "ScriptController.h"
#include "ScriptSourceCode.h"
#include "Settings.h"
#include "UserContentController.h"
#if USE(SUMMIT)
#include "CSSPropertyNames.h"
#include "CSSValueKeywords.h"
#include "FrameInlines.h"
#include "HTMLFrameOwnerElement.h"
#include "SummitContentBlocker.h"
#include "NavigationAction.h"
#include "NavigationRequester.h"
#include "SecurityOrigin.h"
#endif
#include <ranges>
#include <wtf/NeverDestroyed.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/URL.h>
#include <wtf/text/MakeString.h>

namespace WebCore::ContentExtensions {

WTF_MAKE_TZONE_ALLOCATED_IMPL(ContentExtensionsBackend);

#if USE(APPLE_INTERNAL_SDK)
#import <WebKitAdditions/ContentRuleListAdditions.mm>
#else
static void makeSecureIfNecessary(ContentRuleListResults& results, const URL& url, const URL& redirectFrom = { })
{
    if (redirectFrom.host() == url.host() && redirectFrom.protocolIs("https"_s))
        return;

    if (!url.protocolIs("http"_s))
        return;
    if (url.host() == "www.opengl.org"_s
        || url.host() == "webkit.org"_s
        || url.host() == "download"_s)
        results.summary.madeHTTPS = true;
}
#endif

bool ContentExtensionsBackend::shouldBeMadeSecure(const URL& url)
{
    ContentRuleListResults results;
    makeSecureIfNecessary(results, url);
    return results.summary.madeHTTPS;
}

void ContentExtensionsBackend::addContentExtension(const String& identifier, Ref<CompiledContentExtension> compiledContentExtension, URL&& extensionBaseURL, ContentExtension::ShouldCompileCSS shouldCompileCSS)
{
    ASSERT(!identifier.isEmpty());
    if (identifier.isEmpty())
        return;
    
    auto contentExtension = ContentExtension::create(identifier, WTF::move(compiledContentExtension), WTF::move(extensionBaseURL), shouldCompileCSS);
    m_contentExtensions.set(identifier, WTF::move(contentExtension));
}

void ContentExtensionsBackend::removeContentExtension(const String& identifier)
{
    m_contentExtensions.remove(identifier);
}

void ContentExtensionsBackend::removeAllContentExtensions()
{
    m_contentExtensions.clear();
}

auto ContentExtensionsBackend::actionsFromContentRuleList(const ContentExtension& contentExtension, const String& urlString, const ResourceLoadInfo& resourceLoadInfo, ResourceFlags flags) const -> ActionsFromContentRuleList
{
    ActionsFromContentRuleList actionsStruct;
    actionsStruct.contentRuleListIdentifier = contentExtension.identifier();

    const auto& compiledExtension = contentExtension.compiledExtension();

    auto actionLocations = contentExtension.interpretURLFilters(urlString, flags);
    auto& topURLActions = contentExtension.topURLActions(resourceLoadInfo.mainDocumentURL);
    auto& frameURLActions = contentExtension.frameURLActions(resourceLoadInfo.frameURL);
    filterActionsByURLConditions(actionLocations, topURLActions, frameURLActions);

    auto serializedActions = compiledExtension.serializedActions();

    const auto& universalActions = contentExtension.universalActions();
    if (auto totalActionCount = actionLocations.size() + universalActions.size()) {
        Vector<uint32_t> vector(ReserveCapacityTag { }, totalActionCount);
        vector.appendContainerWithMapping(actionLocations, [](uint64_t actionLocation) {
            return static_cast<uint32_t>(actionLocation);
        });
        vector.appendContainerWithMapping(universalActions, [](uint64_t actionLocation) {
            return static_cast<uint32_t>(actionLocation);
        });
        std::ranges::sort(vector);
        // An unflagged action can match both a specific URL alternative and
        // a universal alternative. These collections share serialized action
        // locations; a single action must only be deserialized and applied once.
        removeRepeatedElements(vector);

        // We need to handle IgnoreFollowingRules...
        for (size_t i = 0; i < vector.size(); i++) {
            auto action = DeserializedAction::deserialize(serializedActions, vector[i]);
            if (std::holds_alternative<IgnoreFollowingRulesAction>(action.data()))
                break;
            actionsStruct.actions.append(WTF::move(action));
        }

        // ...and iterate in reverse order to properly deal with IgnorePreviousRules.
        for (auto i = actionsStruct.actions.size(); i; i--) {
            auto action = actionsStruct.actions[i - 1];
            if (std::holds_alternative<IgnorePreviousRulesAction>(action.data())) {
                actionsStruct.sawIgnorePreviousRules = true;
                actionsStruct.actions.removeAt(0, i);
                break;
            }
        }
    }
    return actionsStruct;
}

auto ContentExtensionsBackend::actionsForResourceLoad(const ResourceLoadInfo& resourceLoadInfo, NOESCAPE const RuleListFilter& ruleListFilter) const -> Vector<ActionsFromContentRuleList>
{
#if CONTENT_EXTENSIONS_PERFORMANCE_REPORTING
    MonotonicTime addedTimeStart = MonotonicTime::now();
#endif
    if (m_contentExtensions.isEmpty()
        || !resourceLoadInfo.resourceURL.isValid()
        || resourceLoadInfo.resourceURL.protocolIsData())
        return { };

    const String& urlString = resourceLoadInfo.resourceURL.string();
    ASSERT_WITH_MESSAGE(urlString.containsOnlyASCII(), "A decoded URL should only contain ASCII characters. The matching algorithm assumes the input is ASCII.");

    ASSERT(!(resourceLoadInfo.getResourceFlags() & ActionConditionMask));
    const ResourceFlags flags = resourceLoadInfo.getResourceFlags() | ActionConditionMask;
    Vector<ActionsFromContentRuleList> actionsVector = WTF::compactMap(m_contentExtensions, [&](auto& entry) -> std::optional<ActionsFromContentRuleList> {
        const String identifier = entry.key;
        Ref contentExtension = entry.value;
        if (ruleListFilter(identifier) == ShouldSkipRuleList::Yes)
            return std::nullopt;
        return actionsFromContentRuleList(contentExtension, urlString, resourceLoadInfo, flags);
    });

#if CONTENT_EXTENSIONS_PERFORMANCE_REPORTING
    MonotonicTime addedTimeEnd = MonotonicTime::now();
    dataLogLn("Time added: "_s, (addedTimeEnd - addedTimeStart).microseconds(), " microseconds "_s, resourceLoadInfo.resourceURL.string());
#endif
    return actionsVector;
}

void ContentExtensionsBackend::forEach(NOESCAPE const Function<void(const String&, ContentExtension&)>& apply) const
{
    for (auto& pair : m_contentExtensions)
        apply(pair.key, pair.value);
}

StyleSheetContents* ContentExtensionsBackend::globalDisplayNoneStyleSheet(const String& identifier) const
{
    const auto& contentExtension = m_contentExtensions.get(identifier);
    return contentExtension ? contentExtension->globalDisplayNoneStyleSheet() : nullptr;
}

std::optional<String> customTrackerBlockingMessageForConsole(const ContentRuleListResults& results, const URL& requestURL, const URL& documentURL)
{
#if ENABLE(ADVANCED_PRIVACY_PROTECTIONS)
    bool blockedKnownTracker = results.results.containsIf([](auto& identifierAndResult) {
        auto& [identifier, result] = identifierAndResult;
        if (!result.blockedLoad)
            return false;
        return identifier.startsWith("com.apple."_s) && identifier.endsWith(".TrackingResourceRequestContentBlocker"_s);
    });

    if (!blockedKnownTracker)
        return std::nullopt;

    auto trackerBlockingMessage = "Blocked connection to known tracker"_s;
    if (!requestURL.isEmpty() && !documentURL.isEmpty())
        return makeString(trackerBlockingMessage, ' ', requestURL.string(), " in frame displaying "_s, documentURL.string());

    if (!requestURL.isEmpty())
        return makeString(trackerBlockingMessage, ' ', requestURL.string());

    return trackerBlockingMessage;
#else
    UNUSED_PARAM(results);
    UNUSED_PARAM(requestURL);
    UNUSED_PARAM(documentURL);
    return std::nullopt;
#endif
}

#if USE(SUMMIT)
// The names B_WEBKIT_PROTECTION_EVENT gives the application.
static ASCIILiteral summitResourceTypeName(OptionSet<ResourceType> type)
{
    if (type.contains(ResourceType::TopDocument))
        return "document"_s;
    if (type.contains(ResourceType::ChildDocument))
        return "child-document"_s;
    if (type.contains(ResourceType::Script))
        return "script"_s;
    if (type.contains(ResourceType::Image))
        return "image"_s;
    if (type.contains(ResourceType::StyleSheet))
        return "style-sheet"_s;
    if (type.contains(ResourceType::Font))
        return "font"_s;
    if (type.contains(ResourceType::Media))
        return "media"_s;
    if (type.contains(ResourceType::Fetch))
        return "fetch"_s;
    if (type.contains(ResourceType::WebSocket))
        return "websocket"_s;
    if (type.contains(ResourceType::Ping))
        return "ping"_s;
    return "other"_s;
}
#endif

#if USE(SUMMIT)
// The URL a declarativeNetRequest initiator condition sees (#367): the
// document that started the load, as a URL, or its origin when the document
// has no URL of its own; empty for an opaque origin (no initiator domain).
static URL initiatorURLForDocument(const URL& documentURL, const SecurityOrigin& origin)
{
    if (documentURL.protocolIsInHTTPFamily() || documentURL.protocolIsFile())
        return documentURL;
    if (origin.isOpaque())
        return { };
    return URL { origin.toString() };
}

static URL initiatorURLForContentRules(DocumentLoader& initiatingDocumentLoader, OptionSet<ResourceType> resourceType, Document* currentDocument, const URL& frameURL)
{
    // A page's navigation: as before (the document it leaves, or the URL).
    if (resourceType.contains(ResourceType::TopDocument))
        return frameURL;
    if (resourceType.contains(ResourceType::ChildDocument)) {
        if (auto& requester = initiatingDocumentLoader.triggeringAction().requester())
            return initiatorURLForDocument(requester->url, requester->securityOrigin.get());
        RefPtr frame = initiatingDocumentLoader.frame();
        RefPtr parent = frame ? dynamicDowncast<LocalFrame>(frame->tree().parent()) : nullptr;
        if (RefPtr parentDocument = parent ? parent->document() : nullptr)
            return initiatorURLForDocument(parentDocument->url(), parentDocument->securityOrigin());
        return frameURL;
    }
    if (currentDocument && currentDocument->url().isValid())
        return initiatorURLForDocument(currentDocument->url(), currentDocument->securityOrigin());
    return frameURL;
}
#endif

ContentRuleListResults ContentExtensionsBackend::processContentRuleListsForLoad(Page& page, const URL& url, OptionSet<ResourceType> resourceType, DocumentLoader& initiatingDocumentLoader, const URL& redirectFrom, NOESCAPE const RuleListFilter& ruleListFilter, const String& loadRequestMethod) const
{
    RefPtr<Document> currentDocument;
    URL mainDocumentURL;
    URL frameURL;
    bool mainFrameContext = false;
    // The load's own method: the loader's request is its document's (#367).
    RequestMethod requestMethod = readRequestMethod(loadRequestMethod.isNull() ? initiatingDocumentLoader.request().httpMethod() : loadRequestMethod).value_or(RequestMethod::None);
    auto requestId = WTF::UUID::createVersion4Weak().toString();
    double frameId;
    double parentFrameId;

    if (RefPtr frame = initiatingDocumentLoader.frame()) {
        mainFrameContext = frame->isMainFrame();
        currentDocument = frame->document();
        frameId = mainFrameContext ? 0 : static_cast<double>(frame->frameID().toUInt64());
        parentFrameId = !mainFrameContext && frame->tree().parent() ? static_cast<double>(frame->tree().parent()->frameID().toUInt64()) : -1;

        if (initiatingDocumentLoader.isLoadingMainResource()
            && frame->isMainFrame()
            && resourceType.containsAny({ ResourceType::TopDocument, ResourceType::ChildDocument }))
            mainDocumentURL = url;
        else if (RefPtr page = frame->page())
            mainDocumentURL = page->mainFrameURL();
    }

    if (currentDocument && currentDocument->url().isValid())
        frameURL = currentDocument->url();
    else
        frameURL = url;

    ResourceLoadInfo resourceLoadInfo { url, mainDocumentURL, frameURL, resourceType, mainFrameContext, requestMethod };
#if USE(SUMMIT)
    // declarativeNetRequest's initiatorDomains / excludedInitiatorDomains
    // (#367) become frame-URL conditions; Chrome matches them against the
    // request's initiator: the parent (or the navigating) document for a
    // frame's document, and the origin of documents without a URL of their
    // own (about:blank, srcdoc, blob:, data:). Lists other than Summit's own
    // ("summit-*", whose rules mean the frame) see that URL as the frame URL.
    URL initiatorURL = initiatorURLForContentRules(initiatingDocumentLoader, resourceType, currentDocument.get(), frameURL);
    auto actionsForLoad = [&](const ResourceLoadInfo& info, NOESCAPE const RuleListFilter& filter) {
        if (initiatorURL == info.frameURL)
            return actionsForResourceLoad(info, filter);
        auto actions = actionsForResourceLoad(info, [&](const String& identifier) {
            return isSummitContentRuleList(identifier) ? filter(identifier) : ShouldSkipRuleList::Yes;
        });
        auto initiatorInfo = info;
        initiatorInfo.frameURL = initiatorURL;
        actions.appendVector(actionsForResourceLoad(initiatorInfo, [&](const String& identifier) {
            return isSummitContentRuleList(identifier) ? ShouldSkipRuleList::Yes : filter(identifier);
        }));
        return actions;
    };
    // Summit's own lists ("summit-*", SummitContentBlocker.h; #319 #321).
    // At Standard (the main frame's navigation left a marker list off) a
    // site's own requests are not blocked, except by the lists of trackers
    // behind its own names ("summit-cname-", #341).
    const bool summitStandard = ruleListFilter("summit-level-standard"_s) == ShouldSkipRuleList::Yes;
    const bool firstParty = !mainDocumentURL.isEmpty() && RegistrableDomain { url } == RegistrableDomain { mainDocumentURL };
    auto summitSpares = [&](const String& identifier) {
        return summitStandard && firstParty && isSummitContentRuleList(identifier) && !identifier.startsWith("summit-cname-"_s);
    };
    // So a site's own subresources are not run through the lists that spare
    // them (what those ask of a document, styles, scripts and policies, is
    // for document loads), nor through the CNAME ones when they are on the
    // page's own host, which those never name: every list for every image
    // was 15% of Speedometer's NewsSite suites.
    const bool summitSkipsOwn = summitStandard && firstParty && !resourceType.containsAny({ ResourceType::TopDocument, ResourceType::ChildDocument });
    const bool ownHost = summitSkipsOwn && url.host() == mainDocumentURL.host();
    auto actions = actionsForLoad(resourceLoadInfo, [&](const String& identifier) {
        if (summitSkipsOwn && (summitSpares(identifier) || (ownHost && isSummitContentRuleList(identifier))))
            return ShouldSkipRuleList::Yes;
        return ruleListFilter(identifier);
    });
#else
    auto actions = actionsForResourceLoad(resourceLoadInfo, ruleListFilter);
#endif

    ContentRuleListResults results;
    if (page.httpsUpgradeEnabled())
        makeSecureIfNecessary(results, url, redirectFrom);
#if USE(SUMMIT)
    // The request of the document a loader is loading (not a navigation
    // policy check on the loader of the document that is there).
    const bool isDocumentLoad = resourceType.containsAny({ ResourceType::TopDocument, ResourceType::ChildDocument })
        && initiatingDocumentLoader.isLoadingMainResource() && !initiatingDocumentLoader.isCommitted();
    if (isDocumentLoad)
        initiatingDocumentLoader.summitRequests().reset();
    // A stand-in of Summit's lists ($redirect) wins over blocking, as in
    // uBlock Origin, whatever list blocks; one marked "#summit-redirect-rule"
    // ($redirect-rule) only replaces what something blocks.
    std::optional<std::pair<RedirectAction, String>> summitRedirect;
    {
        static constexpr auto marker = "#summit-redirect-rule"_s;
        bool blocked = false;
        std::optional<std::pair<RedirectAction, String>> plain, ifBlocked;
        for (const auto& list : actions) {
            if (summitSpares(list.contentRuleListIdentifier))
                continue;
            for (const auto& action : list.actions) {
                if (std::holds_alternative<BlockLoadAction>(action.data()))
                    blocked = true;
                auto* redirect = std::get_if<RedirectAction>(&action.data());
                if (!redirect || !isSummitContentRuleList(list.contentRuleListIdentifier))
                    continue;
                auto* target = std::get_if<RedirectAction::URLAction>(&redirect->action);
                if (!target)
                    continue;
                if (target->url.endsWith(marker)) {
                    if (!ifBlocked)
                        ifBlocked = { RedirectAction { RedirectAction::URLAction { target->url.left(target->url.length() - marker.length()) } }, list.contentRuleListIdentifier };
                } else if (!plain)
                    plain = { *redirect, list.contentRuleListIdentifier };
            }
        }
        if (plain)
            summitRedirect = WTF::move(plain);
        else if (ifBlocked && blocked)
            summitRedirect = WTF::move(ifBlocked);
    }
    if (summitRedirect) {
        results.summary.redirected = true;
        results.summary.redirectActions.append({ summitRedirect->first, URL { } });
    }
    bool blockedBySummit = false;
#endif
    results.results.reserveInitialCapacity(actions.size());
    for (const auto& actionsFromContentRuleList : actions) {
        const String& contentRuleListIdentifier = actionsFromContentRuleList.contentRuleListIdentifier;
        ContentRuleListResults::Result result;
#if USE(SUMMIT)
        const bool summitList = isSummitContentRuleList(contentRuleListIdentifier);
        RefPtr summitExtension = summitList ? m_contentExtensions.get(contentRuleListIdentifier) : nullptr;
        if (summitRedirect && summitRedirect->second == contentRuleListIdentifier)
            result.redirected = true;
#endif
        for (const auto& action : actionsFromContentRuleList.actions) {
#if USE(SUMMIT)
            if (summitList) {
                bool handled = false;
                WTF::switchOn(action.data(), [&](const BlockLoadAction&) {
                    handled = summitSpares(contentRuleListIdentifier);
                    if (!handled && !results.summary.redirected)
                        blockedBySummit = true;
                }, [&](const RedirectAction&) {
                    // Chosen above.
                    handled = true;
                }, [&](const NotifyAction& notify) {
                    if (isDocumentLoad && summitExtension)
                        handled = initiatingDocumentLoader.summitRequests().add(*summitExtension, notify.string, url, summitStandard);
                    else
                        handled = notify.string.startsWith("summit:"_s);
                }, [&](const ModifyHeadersAction& modify) {
                    // $csp: the document's response gets the policy.
                    handled = true;
                    if (!isDocumentLoad)
                        return;
                    for (auto& header : modify.responseHeaders) {
                        WTF::switchOn(header.operation, [&](const ModifyHeadersAction::ModifyHeaderInfo::AppendOperation& operation) {
                            if (equalLettersIgnoringASCIICase(operation.header, "content-security-policy"_s))
                                initiatingDocumentLoader.summitRequests().addContentSecurityPolicy(operation.value);
                        }, [&](const ModifyHeadersAction::ModifyHeaderInfo::SetOperation& operation) {
                            if (equalLettersIgnoringASCIICase(operation.header, "content-security-policy"_s))
                                initiatingDocumentLoader.summitRequests().addContentSecurityPolicy(operation.value);
                        }, [&](const ModifyHeadersAction::ModifyHeaderInfo::RemoveOperation&) { });
                    }
                }, [&](const auto&) { });
                if (handled)
                    continue;
            }
#endif
            WTF::switchOn(action.data(), [&](const BlockLoadAction&) {
                if (results.summary.redirected)
                    return;

                results.summary.blockedLoad = true;
                result.blockedLoad = true;
            }, [&](const BlockCookiesAction&) {
                results.summary.blockedCookies = true;
                result.blockedCookies = true;
            }, [&](const CSSDisplayNoneSelectorAction& actionData) {
                if (resourceType.containsAny({ ResourceType::TopDocument, ResourceType::ChildDocument }))
                    initiatingDocumentLoader.addPendingContentExtensionDisplayNoneSelector(contentRuleListIdentifier, actionData.string, action.actionID());
                else if (currentDocument)
                    protect(currentDocument->extensionStyleSheets())->addDisplayNoneSelector(contentRuleListIdentifier, actionData.string, action.actionID());
            }, [&](const NotifyAction& actionData) {
                results.summary.hasNotifications = true;
                result.notifications.append(actionData.string);
            }, [&](const MakeHTTPSAction&) {
                if ((url.protocolIs("http"_s) || url.protocolIs("ws"_s))
                    && (!url.port() || WTF::isDefaultPortForProtocol(url.port().value(), url.protocol()))) {
                    results.summary.madeHTTPS = true;
                    result.madeHTTPS = true;
                }
            }, [&](const IgnorePreviousRulesAction&) {
                RELEASE_ASSERT_NOT_REACHED();
            }, [&](const IgnoreFollowingRulesAction&) {
                RELEASE_ASSERT_NOT_REACHED();
            }, [&] (const ModifyHeadersAction& action) {
                if (initiatingDocumentLoader.allowsActiveContentRuleListActionsForURL(contentRuleListIdentifier, url)) {
                    result.modifiedHeaders = true;
                    results.summary.modifyHeadersActions.append(action);
                }
            }, [&] (const RedirectAction& redirectAction) {
                auto extensionBaseURL = m_contentExtensions.get(contentRuleListIdentifier)->extensionBaseURL();

                // Only the highest priority redirect applies, but same-priority redirects that only remove query parameters compose.
                if (results.summary.redirected) {
                    auto& [winningAction, winningBaseURL] = results.summary.redirectActions.first();
                    if (redirectAction.priority != winningAction.priority || winningBaseURL != extensionBaseURL || !redirectAction.onlyRemovesQueryParameters() || !winningAction.onlyRemovesQueryParameters())
                        return;
                }

                if (initiatingDocumentLoader.allowsActiveContentRuleListActionsForURL(contentRuleListIdentifier, url)) {
                    if (results.summary.blockedLoad)
                        return;

                    result.redirected = true;
                    results.summary.redirected = true;
                    results.summary.redirectActions.append({ redirectAction, WTF::move(extensionBaseURL) });
                }
            }, [&] (const ReportIdentifierAction& reportIdentifierAction) {
                std::optional<String> initiator;
                std::optional<String> documentId;
                std::optional<String> frameType;

                // FIXME: <rdar://159289161> Include the parentDocumentId parameter once we can make it work with site isolation
                if (currentDocument && resourceType.containsAny({ ResourceType::TopDocument, ResourceType::ChildDocument }))
                    documentId = currentDocument->identifier().toString();

                if (resourceType == ResourceType::TopDocument)
                    frameType = "outermost_frame"_s;
                else if (resourceType == ResourceType::ChildDocument)
                    frameType = "sub_frame"_s;

                if (currentDocument && currentDocument->url().isValid()) {
                    auto domain = RegistrableDomain { frameURL };

                    if (!domain.isEmpty())
                        initiator = domain.string();
                }

                // We set the tabId to -1 because it will be filled in by the web extension context.
                // We create a requestId here since ResourceRequest objects don't have one, and it's a non-optional parameter.
                // We set documentLifecycle to null because that will require Safari API to be implemented.
                page.chrome().client().contentRuleListMatchedRule({ { reportIdentifierAction.identifier, reportIdentifierAction.string, contentRuleListIdentifier }, { frameId, parentFrameId, initiatingDocumentLoader.request().httpMethod(), requestId, -1, resourceTypeToStringForMatchedRule(resourceType), url.string(), initiator, documentId, std::nullopt, frameType, std::nullopt } });
            });
        }

        if (!actionsFromContentRuleList.sawIgnorePreviousRules) {
            if (RefPtr styleSheetContents = globalDisplayNoneStyleSheet(contentRuleListIdentifier)) {
                if (resourceType.containsAny({ ResourceType::TopDocument, ResourceType::ChildDocument }))
                    initiatingDocumentLoader.addPendingContentExtensionSheet(contentRuleListIdentifier, *styleSheetContents);
                else if (currentDocument)
                    protect(currentDocument->extensionStyleSheets())->maybeAddContentExtensionSheet(contentRuleListIdentifier, *styleSheetContents);
            }
        }

#if USE(SUMMIT)
        if (summitList) {
            // The cookie notice lists hide something on the main frame's
            // document: look whether they did (#337).
            if (isDocumentLoad && mainFrameContext && contentRuleListIdentifier.startsWith("summit-cookies-"_s))
                initiatingDocumentLoader.summitRequests().setChecksHiddenNotices();
            // What the request was, for the shield panel (#319).
            if (result.blockedLoad || result.redirected) {
                result.notifications.append(makeString("summit:type:"_s, summitResourceTypeName(resourceType)));
                results.summary.hasNotifications = true;
            }
        }
#endif
        results.results.append({ contentRuleListIdentifier, WTF::move(result) });
    }

#if USE(SUMMIT)
    // A frame Summit's lists blocked leaves no empty box, as with uBlock
    // Origin (#321).
    if (blockedBySummit && resourceType.contains(ResourceType::ChildDocument)) {
        if (RefPtr frame = initiatingDocumentLoader.frame(); frame && !frame->isMainFrame()) {
            if (RefPtr owner = frame->ownerElement())
                owner->setInlineStyleProperty(CSSPropertyID::Display, CSSValueID::None, IsImportant::Yes);
        }
    }
#endif

    if (currentDocument) {
        if (results.summary.madeHTTPS) {
            ASSERT(url.protocolIs("http"_s) || url.protocolIs("ws"_s));
            String newProtocol = url.protocolIs("http"_s) ? "https"_s : "wss"_s;
            currentDocument->addConsoleMessage(MessageSource::ContentBlocker, MessageLevel::Info, makeString("Promoted URL from "_s, url.string(), " to "_s, newProtocol));
        }

        if (results.shouldBlock()) {
            String consoleMessage;
            if (auto message = customTrackerBlockingMessageForConsole(results, url, mainDocumentURL))
                consoleMessage = WTF::move(*message);
            else
                consoleMessage = makeString("Content blocker prevented frame displaying "_s, mainDocumentURL.string(), " from loading a resource from "_s, url.string());
            currentDocument->addConsoleMessage(MessageSource::ContentBlocker, MessageLevel::Info, WTF::move(consoleMessage));

            // Quirk for content-blocker interference with Google's anti-flicker optimization (rdar://problem/45968770).
            // https://developers.google.com/optimize/
            if (currentDocument->settings().googleAntiFlickerOptimizationQuirkEnabled()
                && ((equalLettersIgnoringASCIICase(url.host(), "www.google-analytics.com"_s) && equalLettersIgnoringASCIICase(url.path(), "/analytics.js"_s))
                    || (equalLettersIgnoringASCIICase(url.host(), "www.googletagmanager.com"_s) && equalLettersIgnoringASCIICase(url.path(), "/gtm.js"_s)))) {
                if (RefPtr frame = currentDocument->frame())
                    protect(frame->script())->evaluateIgnoringException(ScriptSourceCode { "try { window.dataLayer.hide.end(); console.log('Called window.dataLayer.hide.end() in frame ' + document.URL + ' because the content blocker blocked the load of the https://www.google-analytics.com/analytics.js script'); } catch (e) { }"_s, JSC::SourceTaintedOrigin::Untainted });
            }
        }
    }

    return results;
}

ContentRuleListResults ContentExtensionsBackend::processContentRuleListsForPingLoad(const URL& url, const URL& mainDocumentURL, const URL& frameURL, const String& httpMethod, MainFrameContext mainFrameContext)
{
    RequestMethod requestMethod = readRequestMethod(httpMethod).value_or(RequestMethod::None);
    ResourceLoadInfo resourceLoadInfo { url, mainDocumentURL, frameURL, ResourceType::Ping, mainFrameContext == MainFrameContext::Yes, requestMethod };
    auto actions = actionsForResourceLoad(resourceLoadInfo);

    ContentRuleListResults results;
    makeSecureIfNecessary(results, url);
    for (const auto& actionsFromContentRuleList : actions) {
        for (const auto& action : actionsFromContentRuleList.actions) {
            WTF::visit(WTF::makeVisitor([&](const BlockLoadAction&) {
                results.summary.blockedLoad = true;
            }, [&](const BlockCookiesAction&) {
                results.summary.blockedCookies = true;
            }, [&](const CSSDisplayNoneSelectorAction&) {
            }, [&](const NotifyAction&) {
                // We currently have not implemented notifications from the NetworkProcess to the UIProcess.
            }, [&](const MakeHTTPSAction&) {
                if ((url.protocolIs("http"_s) || url.protocolIs("ws"_s)) && (!url.port() || WTF::isDefaultPortForProtocol(url.port().value(), url.protocol())))
                    results.summary.madeHTTPS = true;
            }, [&](const IgnorePreviousRulesAction&) {
                RELEASE_ASSERT_NOT_REACHED();
            }, [&](const IgnoreFollowingRulesAction&) {
                RELEASE_ASSERT_NOT_REACHED();
            }, [&] (const ModifyHeadersAction&) {
                // We currently have not implemented active actions from the network process (CORS preflight).
            }, [&] (const RedirectAction&) {
                // We currently have not implemented active actions from the network process (CORS preflight).
            }, [&] (const ReportIdentifierAction&) {
                // We currently have not implemented notifications from the NetworkProcess to the UIProcess.
            }), action.data());
        }
    }

    return results;
}

bool ContentExtensionsBackend::shouldBlockLoad(const ResourceLoadInfo& resourceLoadInfo) const
{
    return std::ranges::any_of(actionsForResourceLoad(resourceLoadInfo), [](const auto& actionsFromContentRuleList) {
        return std::ranges::any_of(actionsFromContentRuleList.actions, [](const auto& action) {
            return WTF::switchOn(action.data(), [](const BlockLoadAction&) {
                return true;
            }, [](const IgnorePreviousRulesAction&) -> bool {
                RELEASE_ASSERT_NOT_REACHED();
            }, [](const IgnoreFollowingRulesAction&) -> bool {
                RELEASE_ASSERT_NOT_REACHED();
            }, [](const auto&) {
                return false;
            });
        });
    });
}

bool ContentExtensionsBackend::processContentRuleListsForResourceMonitoring(const URL& url, const URL& mainDocumentURL, const URL& frameURL, OptionSet<ResourceType> resourceType)
{
    return shouldBlockLoad({ url, mainDocumentURL, frameURL, resourceType });
}

const String& ContentExtensionsBackend::displayNoneCSSRule()
{
    static NeverDestroyed<const String> rule(MAKE_STATIC_STRING_IMPL("display:none !important;"));
    return rule;
}

void applyResultsToRequestIfCrossOriginRedirect(ContentRuleListResults&& results, Page* page, ResourceRequest& request)
{
    if (!results.summary.redirected)
        return;

    URL url = request.url();
    for (auto& pair : results.summary.redirectActions)
        pair.first.modifyURL(url, pair.second);

    if (RegistrableDomain { request.url() } == RegistrableDomain { url })
        return;

    applyResultsToRequest(WTF::move(results), page, request, url);
}

void applyResultsToRequest(ContentRuleListResults&& results, Page* page, ResourceRequest& request, const URL& redirectURL)
{
#if USE(SUMMIT)
    // The application is told of the request asked for, not of its
    // stand-in (a data: URL of $redirect).
    URL requestedURL = request.url();
#endif
    if (results.summary.blockedCookies)
        request.setAllowCookies(false);

    if (results.summary.madeHTTPS) {
        ASSERT(!request.url().port() || WTF::isDefaultPortForProtocol(request.url().port().value(), request.url().protocol()));
        request.upgradeInsecureRequest();
    }

    std::ranges::sort(results.summary.modifyHeadersActions, std::ranges::greater { }, &ModifyHeadersAction::priority);

    HashMap<String, ModifyHeadersAction::ModifyHeadersOperationType> headerNameToFirstOperationApplied;
    for (auto& action : results.summary.modifyHeadersActions)
        action.applyToRequest(request, headerNameToFirstOperationApplied);

    if (redirectURL.isEmpty()) {
        for (auto& pair : results.summary.redirectActions)
            pair.first.applyToRequest(request, pair.second);
    } else
        request.setURL(URL { redirectURL });

    if (page && results.shouldNotifyApplication()) {
        results.results.removeAllMatching([](const auto& pair) {
            return !pair.second.shouldNotifyApplication();
        });
#if USE(SUMMIT)
        page->chrome().client().contentRuleListNotification(requestedURL, results);
#else
        page->chrome().client().contentRuleListNotification(request.url(), results);
#endif
    }
}
    
} // namespace WebCore::ContentExtensions

#endif // ENABLE(CONTENT_EXTENSIONS)
