/*
 * Copyright (C) 2022 Apple Inc. All rights reserved.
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
#include "WebExtensionURLSchemeHandler.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "APIData.h"
#include "APIFrameHandle.h"
#include "APIFrameInfo.h"
#include "APIPageConfiguration.h"
#include "WebExtension.h"
#include "WebExtensionContext.h"
#include "WebExtensionController.h"
#include "WebExtensionTab.h"
#include "WebFrameProxy.h"
#include "WebPageProxy.h"
#include "WebURLSchemeTask.h"
#include "WebKitContext.h"
#include "SummitHaikuTypes.h"
#include <wtf/JSONValues.h>
#include <wtf/URLParser.h>
#include <wtf/text/Base64.h>
#include <wtf/text/StringToIntegerConversion.h>
#include "SummitHaikuTypes.h"
#include <WebCore/HTTPHeaderNames.h>
#include <WebCore/MIMETypeRegistry.h>
#include <WebCore/ResourceError.h>
#include <WebCore/ResourceResponse.h>
#include <WebCore/SharedBuffer.h>
#include <WebCore/UserContentURLPattern.h>
#include <wtf/RunLoop.h>
#include <wtf/text/MakeString.h>
#include <cstdlib>
#include <cstring>

namespace WebKit {

static std::optional<String> sandboxPolicyHaiku(WebExtension&, const URL&);

using namespace WebCore;

WebExtensionURLSchemeHandler::WebExtensionURLSchemeHandler(WebExtensionController& controller)
    : m_webExtensionController(controller)
{
}

void WebExtensionURLSchemeHandler::platformStartTask(WebPageProxy& page, WebURLSchemeTask& task)
{
    ASSERT(RunLoop::isMain());
    m_pendingTasks.add(task);
    RunLoop::mainSingleton().dispatch([this, protectedThis = Ref { *this }, task = Ref { task }, page = Ref { page }] {
        // stop() can remove a task before this queued operation reaches the main loop.
        if (!m_pendingTasks.contains(task))
            return;

        URL frameDocumentURL = task->frameInfo().request().url();
        URL requestURL = task->request().url();

        if (frameDocumentURL.isEmpty() || frameDocumentURL.isAboutBlank()) {
            frameDocumentURL = task->request().firstPartyForCookies();
            if (!task->frameInfo().isMainFrame()) {
                if (RefPtr parentFrameHandle = task->frameInfo().parentFrameHandle()) {
                    if (RefPtr parent = WebFrameProxy::webFrame(parentFrameHandle->frameID()))
                        frameDocumentURL = parent->url();
                }
            }
        }

        auto denyAccess = [&] {
            // Missing/disabled extensions and inaccessible resources have identical errors.
            // Distinguishing them would expose which extensions the user has installed.
            task->didComplete(ResourceError("WebExtensionResourceError"_s, B_PERMISSION_DENIED, requestURL,
                "The extension resource is not accessible."_s, ResourceError::Type::AccessControl));
        };

        // Firefox lets an extension's content script load the extension's own
        // files into the page (as <script src>) even when they are not
        // web-accessible; the web process names the content-script world
        // that inserted the element (CachedScriptFetcher; page script cannot
        // set a Sec- header). Only this extension's world counts.
        // SUMMIT_CONTENT_SCRIPT_RESOURCES=0 turns it off.
        auto requestedByOwnContentScript = [&](WebExtensionContext& context) {
            static const bool enabled = [] {
                const char* value = std::getenv("SUMMIT_CONTENT_SCRIPT_RESOURCES");
                return !value || std::strcmp(value, "0");
            }();
            auto world = task->request().httpHeaderField(StringView { "Sec-Summit-Content-Script-World"_s });
            return enabled && !world.isEmpty() && world == makeString("WebExtension-"_s, context.uniqueIdentifier());
        };

        RefPtr controller = m_webExtensionController.get();
        if (!controller) {
            denyAccess();
            return;
        }

        RefPtr context = controller->extensionContext(requestURL);
        if (!context) {
            denyAccess();
            return;
        }

        Ref extension = context->extension();
#if ENABLE(INSPECTOR_EXTENSIONS)
        if (!frameDocumentURL.protocolIs("inspector-resource"_s) && !protocolHostAndPortAreEqual(frameDocumentURL, requestURL))
#else
        if (!protocolHostAndPortAreEqual(frameDocumentURL, requestURL))
#endif
        {
            RefPtr requestingContext = controller->extensionContext(frameDocumentURL);
            auto requestingIdentifier = requestingContext ? requestingContext->uniqueIdentifier() : String { };
            if (!extension->isWebAccessibleResource(requestURL, frameDocumentURL, requestingIdentifier) && !requestedByOwnContentScript(*context)) {
                denyAccess();
                return;
            }
        }

        // Chrome's favicon permission: chrome-extension://ID/_favicon/?pageUrl=URL&size=N
        // is the icon the browser shows for that page (a FAVICON browser command).
        if (requestURL.path() == "/_favicon/"_s || requestURL.path() == "/_favicon"_s) {
            auto missing = [task, requestURL] {
                task->didComplete(ResourceError("WebExtensionResourceError"_s, B_ENTRY_NOT_FOUND, requestURL, "The site has no icon."_s));
            };
            String pageURL;
            String size = "16"_s;
            for (auto& [name, value] : WTF::URLParser::parseURLEncodedForm(requestURL.query())) {
                if (name == "pageUrl"_s)
                    pageURL = value;
                else if (name == "size"_s)
                    size = value;
            }
            BMessage message(B_WEBKIT_BROWSER_COMMAND);
            if (!context->hasPermission("favicon"_s) || pageURL.isEmpty() || message.AddUInt32("command", B_WEBKIT_BROWSER_FAVICON) != B_OK
                || message.AddString("page_url", makeUTF8CString(pageURL).legacyCStringPointer()) != B_OK
                || message.AddInt32("size", std::clamp(parseInteger<int>(size).value_or(16), 1, 256)) != B_OK) {
                missing();
                return;
            }
            context->sendNativeBrowserQueryHaiku(WTF::move(message), "favicon"_s,
                [this, protectedThis = Ref { *this }, task, requestURL, missing](std::expected<String, WebExtensionError>&& result) {
                    if (!m_pendingTasks.contains(task))
                        return;
                    RefPtr value = result ? JSON::Value::parseJSON(*result) : nullptr;
                    RefPtr object = value ? value->asObject() : nullptr;
                    auto dataURL = object ? object->getString("dataURL"_s) : String();
                    auto comma = dataURL.find(',');
                    auto png = comma == notFound || !dataURL.startsWith("data:image/png;base64,"_s) ? std::nullopt
                        : base64Decode(StringView { dataURL }.substring(comma + 1));
                    if (!png || png->isEmpty()) {
                        missing();
                        return;
                    }
                    ResourceResponse response(URL { requestURL }, "image/png"_s, png->size(), { });
                    response.setHTTPStatusCode(200);
                    response.setHTTPHeaderField(HTTPHeaderName::ContentType, "image/png"_s);
                    response.setHTTPHeaderField(HTTPHeaderName::ContentLength, String::number(png->size()));
                    if (task->didReceiveResponse(WTF::move(response)) != WebURLSchemeTask::ExceptionType::None)
                        return;
                    if (task->didReceiveData(SharedBuffer::create(png->span())) != WebURLSchemeTask::ExceptionType::None)
                        return;
                    task->didComplete({ });
                });
            return;
        }

        bool loadingExtensionMainFrame = false;
        if (task->frameInfo().isMainFrame() && requestURL == frameDocumentURL) {
            if (!context->isURLForThisExtension(page->configuration().requiredWebExtensionBaseURL())) {
                task->didComplete(ResourceError("WebExtensionResourceError"_s, B_NOT_ALLOWED, requestURL,
                    "The page is not configured for this extension."_s));
                return;
            }
            loadingExtensionMainFrame = true;
        }

        auto result = extension->resourceDataForPath(requestURL.path().toString());
        if (!result) {
            context->recordErrorIfNeeded(result.error());
            task->didComplete(ResourceError("WebExtensionResourceError"_s, B_ENTRY_NOT_FOUND, requestURL,
                "The extension resource could not be read."_s));
            return;
        }
        Ref resourceData = result.value();

        if (loadingExtensionMainFrame) {
            if (auto tab = context->getTab(page->identifier()))
                context->addExtensionTabPage(page, *tab);
        }

        auto mimeType = extension->resourceMIMETypeForPath(requestURL.path().toString());
        resourceData = context->localizedResourceData(WTF::move(resourceData), mimeType).releaseNonNull();

        // Extension text is UTF-8, as in Chrome and Firefox: without a
        // charset, a script or a page without <meta charset> (the generated
        // background page) would be read as windows-1252.
        bool isText = mimeType.startsWith("text/"_s) || MIMETypeRegistry::isSupportedJavaScriptMIMEType(mimeType)
            || MIMETypeRegistry::isSupportedJSONMIMEType(mimeType) || mimeType.endsWith("+xml"_s) || mimeType == "application/xml"_s;
        ResourceResponse response(URL { requestURL }, String { mimeType }, resourceData->size(), isText ? "UTF-8"_s : String { });
        response.setHTTPStatusCode(200);
        response.setHTTPHeaderField(HTTPHeaderName::AccessControlAllowOrigin, "*"_s);
        response.setHTTPHeaderField(HTTPHeaderName::ContentSecurityPolicy, sandboxPolicyHaiku(extension, requestURL).value_or(extension->contentSecurityPolicy()));
        // Chrome's cross_origin_embedder_policy and cross_origin_opener_policy
        // (#379): extension pages can be cross-origin isolated.
        if (RefPtr manifest = extension->manifestObject()) {
            for (auto [key, header] : { std::pair { "cross_origin_embedder_policy"_s, HTTPHeaderName::CrossOriginEmbedderPolicy }, std::pair { "cross_origin_opener_policy"_s, HTTPHeaderName::CrossOriginOpenerPolicy } }) {
                RefPtr policy = manifest->getObject(key);
                if (auto value = policy ? policy->getString("value"_s) : String { }; !value.isEmpty() && !value.contains('\n') && !value.contains('\r'))
                    response.setHTTPHeaderField(header, value);
            }
        }
        response.setHTTPHeaderField(HTTPHeaderName::ContentLength, String::number(resourceData->size()));
        response.setHTTPHeaderField(HTTPHeaderName::ContentType, isText ? makeString(mimeType, "; charset=utf-8"_s) : mimeType);

        if (task->didReceiveResponse(WTF::move(response)) != WebURLSchemeTask::ExceptionType::None)
            return;
        if (task->didReceiveData(SharedBuffer::create(resourceData->span())) != WebURLSchemeTask::ExceptionType::None)
            return;
        task->didComplete({ });
    });
}

// sandbox.pages (#379): a sandboxed page gets a unique origin (the CSP
// sandbox directive), so no extension APIs, and may eval. Its policy is
// content_security_policy.sandbox (Manifest V3) or sandbox.content_security_policy
// (V2), else Chrome's default; one without a sandbox directive gets Chrome's.
static std::optional<String> sandboxPolicyHaiku(WebExtension& extension, const URL& url)
{
    RefPtr manifest = extension.manifestObject();
    RefPtr sandbox = manifest ? manifest->getObject("sandbox"_s) : nullptr;
    RefPtr pages = sandbox ? sandbox->getArray("pages"_s) : nullptr;
    if (!pages)
        return std::nullopt;
    auto path = url.path().toString();
    if (path.startsWith('/'))
        path = path.substring(1);
    bool sandboxed = false;
    for (Ref page : *pages) {
        auto pattern = page->asString();
        if (pattern.startsWith('/'))
            pattern = pattern.substring(1);
        if (!pattern.isEmpty() && WebCore::matchesWildcardPattern(pattern, path)) {
            sandboxed = true;
            break;
        }
    }
    if (!sandboxed)
        return std::nullopt;
    static constexpr auto defaultSandbox = "sandbox allow-scripts allow-forms allow-popups allow-modals"_s;
    String policy;
    if (RefPtr policies = manifest->getObject("content_security_policy"_s))
        policy = policies->getString("sandbox"_s);
    if (policy.isEmpty())
        policy = sandbox->getString("content_security_policy"_s);
    if (policy.isEmpty() || policy.contains('\n') || policy.contains('\r'))
        return makeString(defaultSandbox, "; script-src 'self' 'unsafe-inline' 'unsafe-eval'; child-src 'self';"_s);
    bool hasSandbox = false;
    for (auto directive : StringView { policy }.split(';')) {
        auto trimmed = directive.trim([](char16_t character) { return character == ' ' || character == '\t'; });
        if (trimmed.startsWithIgnoringASCIICase("sandbox"_s) && (trimmed.length() == 7 || trimmed[7] == ' '))
            hasSandbox = true;
    }
    return hasSandbox ? policy : makeString(defaultSandbox, "; "_s, policy);
}

void WebExtensionURLSchemeHandler::platformStopTask(WebPageProxy&, WebURLSchemeTask& task)
{
    ASSERT(RunLoop::isMain());
    m_pendingTasks.remove(task);
}

void WebExtensionURLSchemeHandler::platformTaskCompleted(WebURLSchemeTask& task)
{
    ASSERT(RunLoop::isMain());
    m_pendingTasks.remove(task);
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
