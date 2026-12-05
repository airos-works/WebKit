/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "WebExtensionWebRequestFilter.h"

#if ENABLE(WK_WEB_EXTENSIONS)

#include "WebExtensionFrameIdentifier.h"
#include <WebCore/ResourceError.h>
#include <wtf/text/MakeString.h>

namespace WebKit {

String webExtensionWebRequestResourceType(const ResourceLoadInfo& resource, bool firefoxFamily)
{
    switch (resource.type) {
    case ResourceLoadInfo::Type::ApplicationManifest: return firefoxFamily ? "web_manifest"_s : "other"_s;
    case ResourceLoadInfo::Type::Beacon: return firefoxFamily ? "beacon"_s : "ping"_s;
    case ResourceLoadInfo::Type::CSPReport: return "csp_report"_s;
    case ResourceLoadInfo::Type::Document: return resource.parentFrameID ? "sub_frame"_s : "main_frame"_s;
    case ResourceLoadInfo::Type::Font: return "font"_s;
    case ResourceLoadInfo::Type::Image: return "image"_s;
    case ResourceLoadInfo::Type::Media: return "media"_s;
    case ResourceLoadInfo::Type::Object: return "object"_s;
    case ResourceLoadInfo::Type::Ping: return "ping"_s;
    case ResourceLoadInfo::Type::Script: return "script"_s;
    case ResourceLoadInfo::Type::Stylesheet: return "stylesheet"_s;
    case ResourceLoadInfo::Type::Fetch:
    case ResourceLoadInfo::Type::XMLHTTPRequest: return "xmlhttprequest"_s;
    case ResourceLoadInfo::Type::XSLT: return firefoxFamily ? "xslt"_s : "other"_s;
    case ResourceLoadInfo::Type::Other: return "other"_s;
#if USE(SUMMIT_EXTENSIONS)
    case ResourceLoadInfo::Type::WebSocket: return "websocket"_s;
#endif
    }
    ASSERT_NOT_REACHED();
    return "other"_s;
}

bool webExtensionIsFirefoxPackageHaiku(const JSON::Object* manifest)
{
    if (!manifest)
        return false;
    for (auto key : { "browser_specific_settings"_s, "applications"_s }) {
        if (RefPtr settings = manifest->getObject(key); settings && settings->getValue("gecko"_s))
            return true;
    }
    return false;
}

String webExtensionWebRequestErrorString(const WebCore::ResourceError& error, bool firefoxFamily)
{
    auto pick = [&](ASCIILiteral chrome, ASCIILiteral firefox) -> String {
        return firefoxFamily ? String { firefox } : String { chrome };
    };
    auto description = error.localizedDescription();
    if (description.startsWith("net::ERR_"_s) || description.startsWith("NS_"_s))
        return firefoxFamily && description == "net::ERR_CONNECTION_CLOSED"_s ? String { "NS_ERROR_NET_INTERRUPT"_s } : description;
    if ((error.domain() == "WebKitErrorDomain"_s && error.errorCode() == 104))
        return pick("net::ERR_BLOCKED_BY_CLIENT"_s, "NS_ERROR_ABORT"_s);
    if (error.isCancellation())
        return pick("net::ERR_ABORTED"_s, "NS_BINDING_ABORTED"_s);
    if (error.isTimeout())
        return pick("net::ERR_TIMED_OUT"_s, "NS_ERROR_NET_TIMEOUT"_s);
    if (error.isAccessControl())
        return pick("net::ERR_FAILED"_s, "NS_ERROR_DOM_BAD_URI"_s);
    if (error.domain() == "CurlErrorDomain"_s) {
        // libcurl's CURLcode.
        switch (error.errorCode()) {
        case 5: // CURLE_COULDNT_RESOLVE_PROXY
            return pick("net::ERR_PROXY_CONNECTION_FAILED"_s, "NS_ERROR_UNKNOWN_PROXY_HOST"_s);
        case 6: // CURLE_COULDNT_RESOLVE_HOST
            return pick("net::ERR_NAME_NOT_RESOLVED"_s, "NS_ERROR_UNKNOWN_HOST"_s);
        case 7: // CURLE_COULDNT_CONNECT
            return pick("net::ERR_CONNECTION_REFUSED"_s, "NS_ERROR_CONNECTION_REFUSED"_s);
        case 28: // CURLE_OPERATION_TIMEDOUT
            return pick("net::ERR_TIMED_OUT"_s, "NS_ERROR_NET_TIMEOUT"_s);
        case 35: // CURLE_SSL_CONNECT_ERROR
            return pick("net::ERR_SSL_PROTOCOL_ERROR"_s, "NS_ERROR_NET_INTERRUPT"_s);
        case 47: // CURLE_TOO_MANY_REDIRECTS
            return pick("net::ERR_TOO_MANY_REDIRECTS"_s, "NS_ERROR_REDIRECT_LOOP"_s);
        case 52: // CURLE_GOT_NOTHING
            return pick("net::ERR_EMPTY_RESPONSE"_s, "NS_ERROR_NET_RESET"_s);
        case 55: // CURLE_SEND_ERROR
        case 56: // CURLE_RECV_ERROR
            return pick("net::ERR_CONNECTION_RESET"_s, "NS_ERROR_NET_RESET"_s);
        case 60: // CURLE_PEER_FAILED_VERIFICATION
            return pick("net::ERR_CERT_AUTHORITY_INVALID"_s, "SEC_ERROR_UNKNOWN_ISSUER"_s);
        default:
            break;
        }
    }
    return pick("net::ERR_FAILED"_s, "NS_ERROR_FAILURE"_s);
}

Ref<JSON::Object> webExtensionWebRequestDetails(const ResourceLoadInfo& resource, WebExtensionTabIdentifier tab, std::optional<WebCore::FrameIdentifier> mainFrameIdentifier, bool firefoxFamily)
{
    auto result = JSON::Object::create();
    // ResourceLoadInfo retains actual Core identifiers. Normalize only the
    // known main frame to the WebExtension sentinel, including a child's parent.
    // The UI process snapshots main-frame identity before any background wake.
    auto normalizedFrame = [&](std::optional<WebCore::FrameIdentifier> identifier) {
        if (!identifier)
            return WebExtensionFrameConstants::NoneIdentifier;
        if (identifier == mainFrameIdentifier)
            return WebExtensionFrameConstants::MainFrameIdentifier;
        return toWebExtensionFrameIdentifier(identifier);
    };
    auto frame = resource.frameID && !resource.parentFrameID
        ? WebExtensionFrameConstants::MainFrameIdentifier : normalizedFrame(resource.frameID);
    auto parent = normalizedFrame(resource.parentFrameID);
    result->setDouble("frameId"_s, toWebAPI(frame));
    result->setDouble("parentFrameId"_s, toWebAPI(parent));
    result->setString("requestId"_s, makeString(resource.resourceLoadID.toUInt64()));
    result->setDouble("timeStamp"_s, floor(resource.eventTimestamp.secondsSinceEpoch().milliseconds()));
    result->setString("url"_s, resource.originalURL.string());
    result->setDouble("tabId"_s, toWebAPI(tab));
    result->setString("type"_s, webExtensionWebRequestResourceType(resource, firefoxFamily));
    result->setString("method"_s, resource.originalHTTPMethod);
#if USE(SUMMIT_EXTENSIONS)
    // #371: each family's own fields.
    bool isTopDocument = resource.type == ResourceLoadInfo::Type::Document && !resource.parentFrameID;
    RefPtr<JSON::Object> extra;
    if (!resource.extraDetailsJSON.isEmpty()) {
        if (RefPtr value = JSON::Value::parseJSON(resource.extraDetailsJSON))
            extra = value->asObject();
    }
    if (firefoxFamily) {
        if (!resource.originURL.isEmpty())
            result->setString("originUrl"_s, resource.originURL.string());
        if (!isTopDocument && !resource.documentURL.isEmpty())
            result->setString("documentUrl"_s, resource.documentURL.string());
        result->setBoolean("thirdParty"_s, resource.thirdParty);
        result->setBoolean("incognito"_s, resource.incognito);
        if (extra) {
            if (RefPtr ancestors = extra->getArray("frameAncestors"_s))
                result->setArray("frameAncestors"_s, ancestors.releaseNonNull());
            if (auto store = extra->getString("cookieStoreId"_s); !store.isNull())
                result->setString("cookieStoreId"_s, store);
        }
        Ref classification = JSON::Object::create();
        classification->setArray("firstParty"_s, JSON::Array::create());
        classification->setArray("thirdParty"_s, JSON::Array::create());
        result->setObject("urlClassification"_s, WTF::move(classification));
        result->setValue("proxyInfo"_s, JSON::Value::null());
        result->setDouble("requestSize"_s, resource.requestSize);
        result->setDouble("responseSize"_s, resource.responseSize);
    } else {
        if (!resource.initiatorOrigin.isEmpty() && !isTopDocument)
            result->setString("initiator"_s, resource.initiatorOrigin);
        else if (!resource.initiatorOrigin.isEmpty() && resource.initiatorOrigin != "null"_s)
            result->setString("initiator"_s, resource.initiatorOrigin);
        if (resource.frameID || resource.type == ResourceLoadInfo::Type::Document) {
            bool isSubframe = resource.parentFrameID.has_value();
            result->setString("frameType"_s, isSubframe ? "sub_frame"_s : "outermost_frame"_s);
            result->setString("documentLifecycle"_s, "active"_s);
        }
        if (extra) {
            if (auto parentDocument = extra->getString("parentDocumentId"_s); !parentDocument.isEmpty())
                result->setString("parentDocumentId"_s, parentDocument);
        }
    }
    if (!resource.remoteIP.isEmpty())
        result->setString("ip"_s, resource.remoteIP);
#endif
    if (resource.documentID)
        result->setString("documentId"_s, resource.documentID->toString());
    return result;
}

String webExtensionWebRequestStatusLine(const String& httpVersion, int statusCode, const String& statusText)
{
    // Non-HTTP and incomplete responses need not have protocol/status metadata.
    // Do not invent an HTTP version or a successful response for them.
    if (httpVersion.isEmpty() || statusCode <= 0)
        return emptyString();
    if (statusText.isEmpty())
        return makeString(httpVersion, ' ', statusCode);
    return makeString(httpVersion, ' ', statusCode, ' ', statusText);
}

std::expected<WebExtensionWebRequestFilter, String> WebExtensionWebRequestFilter::parse(const JSON::Value& value, bool firefoxFamily)
{
    RefPtr object = value.asObject();
    if (!object)
        return makeUnexpected("The webRequest filter must be an object."_s);
    for (auto& entry : *object) {
        if (entry.key != "urls"_s && entry.key != "types"_s && entry.key != "tabId"_s && entry.key != "windowId"_s && entry.key != "incognito"_s)
            return makeUnexpected(makeString("Unsupported webRequest filter field: "_s, entry.key));
    }
    RefPtr urls = object->getArray("urls"_s);
    if (!urls)
        return makeUnexpected("The webRequest filter requires an array of URL patterns."_s);
    WebExtensionWebRequestFilter result;
    result.m_firefoxFamily = firefoxFamily;
    if (RefPtr incognito = object->getValue("incognito"_s)) {
        auto flag = incognito->asBoolean();
        if (!flag)
            return makeUnexpected("The webRequest filter's incognito must be a boolean."_s);
        result.m_incognito = *flag;
    }
    for (auto& value : *urls) {
        auto patternString = value->asString();
        if (patternString.isEmpty())
            return makeUnexpected("Every webRequest URL pattern must be a nonempty string."_s);
        // Chrome and Firefox accept WebSocket patterns (Privacy Badger lists
        // ws://*/* beside http://*/*). This port's patterns have no ws or wss
        // scheme, so they can match nothing here: leave them out rather than
        // failing the listener, which aborted the extension's startup.
        if (patternString.startsWith("ws://"_s) || patternString.startsWith("wss://"_s)) {
            // Matched as the http(s) URL of the WebSocket (#372).
            auto httpPattern = makeString(patternString.startsWith("wss://"_s) ? "https"_s : "http"_s, patternString.substring(patternString.find(':')));
            if (RefPtr pattern = WebExtensionMatchPattern::getOrCreate(httpPattern); pattern && pattern->isSupported())
                result.m_webSocketPatterns.append(pattern.releaseNonNull());
            continue;
        }
        RefPtr pattern = WebExtensionMatchPattern::getOrCreate(patternString);
        if (!pattern || !pattern->isSupported())
            return makeUnexpected(makeString("Invalid webRequest URL pattern: "_s, patternString));
        result.m_urlPatterns.append(pattern.releaseNonNull());
    }
    if (RefPtr types = object->getValue("types"_s)) {
        RefPtr array = types->asArray();
        if (!array)
            return makeUnexpected("The webRequest resource types must be an array of strings."_s);
        result.m_types.emplace();
        for (auto& value : *array) {
            auto name = value->asString();
            if (name != "main_frame"_s && name != "sub_frame"_s && name != "stylesheet"_s
                && name != "script"_s && name != "image"_s && name != "font"_s && name != "object"_s
                && name != "xmlhttprequest"_s && name != "ping"_s && name != "csp_report"_s
                && name != "media"_s && name != "websocket"_s && name != "web_manifest"_s
                && name != "xslt"_s && name != "beacon"_s && name != "other"_s
                // Every webRequest.ResourceType value is accepted (#360, #371): Chrome's
                // webbundle and Firefox's types, which this engine never sends.
                && name != "webbundle"_s && name != "object_subrequest"_s && name != "imageset"_s
                && name != "xml_dtd"_s && name != "speculative"_s && name != "json"_s && name != "webtransport"_s)
                return makeUnexpected("Unknown webRequest resource type."_s);
            result.m_types->addVoid(name);
        }
    }
    if (RefPtr tab = object->getValue("tabId"_s)) {
        auto number = tab->asDouble();
        result.m_tab = number ? toWebExtensionTabIdentifier(*number) : std::nullopt;
        if (!result.m_tab)
            return makeUnexpected("The webRequest tabId must be a tab identifier or -1."_s);
    }
    if (RefPtr window = object->getValue("windowId"_s)) {
        auto number = window->asDouble();
        result.m_window = number ? toWebExtensionWindowIdentifier(*number) : std::nullopt;
        if (!result.m_window || isCurrent(result.m_window))
            return makeUnexpected("The webRequest windowId must be a window identifier or -1."_s);
    }
    return result;
}

bool WebExtensionWebRequestFilter::matches(const ResourceLoadInfo& resource, WebExtensionTabIdentifier tab, WebExtensionWindowIdentifier window) const
{
    if (m_tab && *m_tab != tab)
        return false;
    if (m_window && *m_window != window)
        return false;
    if (m_types && !m_types->contains(webExtensionWebRequestResourceType(resource, m_firefoxFamily)))
        return false;
#if USE(SUMMIT_EXTENSIONS)
    if (m_incognito && *m_incognito != resource.incognito)
        return false;
    if (resource.originalURL.protocolIs("ws"_s) || resource.originalURL.protocolIs("wss"_s)) {
        // <all_urls> and *:// patterns cover WebSockets too, as in Firefox.
        URL httpURL = resource.originalURL;
        httpURL.setProtocol(resource.originalURL.protocolIs("wss"_s) ? "https"_s : "http"_s);
        if (m_webSocketPatterns.containsIf([&](auto& pattern) { return pattern->matchesURL(httpURL); }))
            return true;
        return m_urlPatterns.containsIf([&](auto& pattern) { return (pattern->matchesAllURLs() || pattern->scheme() == "*"_s) && pattern->matchesURL(httpURL); });
    }
#endif
    return m_urlPatterns.containsIf([&](auto& pattern) { return pattern->matchesURL(resource.originalURL); });
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS)
