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
#include "WebExtensionNavigationParameters.h"

#if ENABLE(WK_WEB_EXTENSIONS)

#include "WebExtensionFrameIdentifier.h"
#include <wtf/text/MakeString.h>

namespace WebKit {

std::expected<WebExtensionTabIdentifier, String> parseWebExtensionNavigationTab(const JSON::Value* details)
{
    RefPtr object = details ? details->asObject() : nullptr;
    auto number = object ? object->getDouble("tabId"_s) : std::nullopt;
    if (!number)
        return makeUnexpected("The 'details' value must be an object with a numeric 'tabId'."_s);
    auto identifier = toWebExtensionTabIdentifier(*number);
    if (!isValid(identifier))
        return makeUnexpected("The 'tabId' value is not a tab identifier."_s);
    return *identifier;
}

std::expected<WebExtensionFrameIdentifier, String> parseWebExtensionNavigationFrame(const JSON::Value* details)
{
    RefPtr object = details ? details->asObject() : nullptr;
    auto number = object ? object->getDouble("frameId"_s) : std::nullopt;
    if (!number)
        return makeUnexpected("The 'details' value must be an object with a numeric 'frameId'."_s);
    auto identifier = toWebExtensionFrameIdentifier(*number);
    if (!isValid(identifier))
        return makeUnexpected("The 'frameId' value is not a frame identifier."_s);
    return *identifier;
}

#if USE(SUMMIT_EXTENSIONS)
// webExtensionIsFirefoxPackageHaiku() is in WebExtensionWebRequestFilter.cpp.

// Firefox's webNavigation.onErrorOccurred error: "Error code " and the
// nsresult of the failure, decimal. Chrome's net::ERR_* names map to the
// nsresult Firefox reports for the same failure.
static String firefoxNavigationErrorHaiku(const String& chromeError)
{
    static constexpr std::pair<ASCIILiteral, uint32_t> codes[] {
        { "net::ERR_ABORTED"_s, 0x804B0002 }, // NS_BINDING_ABORTED
        { "net::ERR_NAME_NOT_RESOLVED"_s, 0x804B001E }, // NS_ERROR_UNKNOWN_HOST
        { "net::ERR_CONNECTION_REFUSED"_s, 0x804B000D }, // NS_ERROR_CONNECTION_REFUSED
        { "net::ERR_TIMED_OUT"_s, 0x804B000E }, // NS_ERROR_NET_TIMEOUT
        { "net::ERR_CONNECTION_RESET"_s, 0x804B0014 }, // NS_ERROR_NET_RESET
        { "net::ERR_CONNECTION_CLOSED"_s, 0x804B0014 }, // NS_ERROR_NET_RESET
        { "net::ERR_EMPTY_RESPONSE"_s, 0x804B0024 }, // NS_ERROR_NET_EMPTY_RESPONSE
        { "net::ERR_TOO_MANY_REDIRECTS"_s, 0x804B001F }, // NS_ERROR_REDIRECT_LOOP
        { "net::ERR_FILE_NOT_FOUND"_s, 0x80520012 }, // NS_ERROR_FILE_NOT_FOUND
        { "net::ERR_UNKNOWN_URL_SCHEME"_s, 0x804B0012 }, // NS_ERROR_UNKNOWN_PROTOCOL
        { "net::ERR_INVALID_URL"_s, 0x804B000A }, // NS_ERROR_MALFORMED_URI
        { "net::ERR_UNSAFE_PORT"_s, 0x804B0013 }, // NS_ERROR_PORT_ACCESS_NOT_ALLOWED
        { "net::ERR_BLOCKED_BY_CLIENT"_s, 0x80004004 }, // NS_ERROR_ABORT
        { "net::ERR_PROXY_CONNECTION_FAILED"_s, 0x804B0048 }, // NS_ERROR_PROXY_CONNECTION_REFUSED
        { "net::ERR_INTERNET_DISCONNECTED"_s, 0x804B0010 }, // NS_ERROR_OFFLINE
        { "net::ERR_CERT_AUTHORITY_INVALID"_s, 0x805A1FF3 }, // SEC_ERROR_UNKNOWN_ISSUER
        { "net::ERR_CONTENT_DECODING_FAILED"_s, 0x804B001B }, // NS_ERROR_INVALID_CONTENT_ENCODING
        { "net::ERR_CONTENT_LENGTH_MISMATCH"_s, 0x804B003D }, // NS_ERROR_NET_PARTIAL_TRANSFER
    };
    uint32_t code = 0x80004005; // NS_ERROR_FAILURE
    for (auto& entry : codes) {
        if (chromeError == entry.first) {
            code = entry.second;
            break;
        }
    }
    return makeString("Error code "_s, code);
}

// Chrome's frame details every webNavigation frame object carries (#375).
static void addFrameDetailsHaiku(JSON::Object& result, const WebExtensionFrameParameters& frame)
{
    // getFrame's details have no frameId: the main frame is the one without a parent.
    bool mainFrame = frame.parentFrameIdentifier == WebExtensionFrameConstants::NoneIdentifier;
    result.setString("frameType"_s, mainFrame ? "outermost_frame"_s : "sub_frame"_s);
    // Summit has no prerendering; frames in the back/forward cache are not
    // reported (as in Chrome, which reports them as "cached" only there).
    result.setString("documentLifecycle"_s, "active"_s);
    if (frame.parentDocumentIdentifier)
        result.setString("parentDocumentId"_s, frame.parentDocumentIdentifier->toString());
    result.setInteger("processId"_s, frame.processIdentifier ? static_cast<int>(*frame.processIdentifier) : -1);
}
#endif

Ref<JSON::Object> webExtensionNavigationFrameJSON(const WebExtensionFrameParameters& frame)
{
    auto result = JSON::Object::create();
    result->setBoolean("errorOccurred"_s, frame.errorOccurred);
    result->setDouble("parentFrameId"_s, toWebAPI(frame.parentFrameIdentifier));
    result->setString("url"_s, frame.url ? frame.url->string() : emptyString());
    if (frame.frameIdentifier)
        result->setDouble("frameId"_s, toWebAPI(*frame.frameIdentifier));
    if (frame.documentIdentifier)
        result->setString("documentId"_s, frame.documentIdentifier->toString());
#if USE(SUMMIT_EXTENSIONS)
    addFrameDetailsHaiku(result.get(), frame);
#endif
    return result;
}

RefPtr<JSON::Object> webExtensionNavigationEventJSON(WebExtensionTabIdentifier tabID, const WebExtensionFrameParameters& frame, WallTime timestamp
#if USE(SUMMIT_EXTENSIONS)
    , bool firefoxPackage
#endif
    )
{
    if (!frame.url || !frame.frameIdentifier)
        return nullptr;
    auto result = JSON::Object::create();
    result->setString("url"_s, frame.url->string());
    result->setDouble("tabId"_s, toWebAPI(tabID));
    result->setDouble("frameId"_s, toWebAPI(*frame.frameIdentifier));
    result->setDouble("parentFrameId"_s, toWebAPI(frame.parentFrameIdentifier));
    result->setDouble("timeStamp"_s, floor(timestamp.approximate<WallTime>().secondsSinceEpoch().milliseconds()));
    if (frame.documentIdentifier)
        result->setString("documentId"_s, frame.documentIdentifier->toString());
#if USE(SUMMIT_EXTENSIONS)
    addFrameDetailsHaiku(result.get(), frame);
    if (!frame.transitionType.isNull()) {
        result->setString("transitionType"_s, frame.transitionType);
        auto qualifiers = JSON::Array::create();
        for (auto& qualifier : frame.transitionQualifiers)
            qualifiers->pushString(qualifier);
        result->setArray("transitionQualifiers"_s, WTF::move(qualifiers));
    }
    if (!frame.error.isNull())
        result->setString("error"_s, firefoxPackage ? firefoxNavigationErrorHaiku(frame.error) : frame.error);
#endif
    return result;
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS)
