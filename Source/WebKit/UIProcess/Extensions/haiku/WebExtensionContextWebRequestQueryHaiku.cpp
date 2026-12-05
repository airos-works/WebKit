/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
// Firefox's webRequest.filterResponseData() and webRequest.getSecurityInfo()
// (#383): the UI process checks the extension's access to the request, then
// attaches the filter in the network process (NetworkStreamFilterHaiku.h) or
// describes the connection's certificates.
#include "config.h"
#include "WebExtensionContext.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "NetworkProcessMessages.h"
#include "NetworkProcessProxy.h"
#include "WebExtensionTab.h"
#include "WebExtensionWebRequestDetailsHaiku.h"
#include "WebFrameProxy.h"
#include "WebPageProxy.h"
#include "WebProcessProxy.h"
#include "WebsiteDataStore.h"
#include <WebCore/CertificateInfo.h>
#include <WebCore/CertificateSummary.h>
#include <pal/crypto/CryptoDigest.h>
#include <wtf/JSONValues.h>
#include <wtf/text/Base64.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringBuilder.h>
#include <wtf/text/StringToIntegerConversion.h>

namespace WebKit {

namespace {

String colonHex(std::span<const uint8_t> bytes)
{
    StringBuilder builder;
    for (size_t index = 0; index < bytes.size(); ++index) {
        if (index)
            builder.append(':');
        builder.append(hex(bytes[index], 2));
    }
    return builder.toString();
}

Vector<uint8_t> digest(PAL::Crypto::CryptoDigest::Algorithm algorithm, std::span<const uint8_t> bytes)
{
    auto crypto = PAL::Crypto::CryptoDigest::create(algorithm);
    crypto->addBytes(bytes);
    return crypto->computeHash();
}

#if USE(CURL)
// The curl port keeps certificates as PEM: the DER bytes are its base64 body.
Vector<uint8_t> derBytes(std::span<const uint8_t> certificate)
{
    auto text = String { byteCast<Latin1Character>(certificate) };
    if (!text.startsWith("-----BEGIN"_s))
        return Vector<uint8_t> { certificate };
    auto start = text.find('\n');
    auto end = text.find("-----END"_s);
    if (start == notFound || end == notFound || end <= start)
        return Vector<uint8_t> { certificate };
    StringBuilder body;
    for (auto character : StringView { text }.substring(start + 1, end - start - 1).codeUnits()) {
        if (!isASCIIWhitespace(character))
            body.append(character);
    }
    auto decoded = base64Decode(body.toString());
    return decoded ? WTF::move(*decoded) : Vector<uint8_t> { certificate };
}

Ref<JSON::Object> certificateDetails(const WebCore::CertificateInfo::Certificate& pem, const String& issuer, bool rawDER)
{
    auto der = derBytes(pem.span());
    Ref certificate = JSON::Object::create();
    WebCore::CertificateInfo single { 0, WebCore::CertificateInfo::CertificateChain { pem } };
    if (auto summary = single.summary()) {
        certificate->setString("subject"_s, summary->subject);
        Ref validity = JSON::Object::create();
        validity->setDouble("start"_s, summary->validFrom.milliseconds());
        validity->setDouble("end"_s, summary->validUntil.milliseconds());
        certificate->setObject("validity"_s, WTF::move(validity));
    }
    certificate->setString("issuer"_s, issuer);
    Ref fingerprint = JSON::Object::create();
    fingerprint->setString("sha1"_s, colonHex(digest(PAL::Crypto::CryptoDigest::Algorithm::SHA_1, der.span())));
    fingerprint->setString("sha256"_s, colonHex(digest(PAL::Crypto::CryptoDigest::Algorithm::SHA_256, der.span())));
    certificate->setObject("fingerprint"_s, WTF::move(fingerprint));
    certificate->setBoolean("isBuiltInRoot"_s, false);
    if (rawDER) {
        Ref bytes = JSON::Array::create();
        for (auto byte : der)
            bytes->pushInteger(byte);
        certificate->setArray("rawDER"_s, WTF::move(bytes));
    }
    return certificate;
}
#endif

} // namespace

void WebExtensionContext::webRequestQueryHaiku(std::optional<WebCore::FrameIdentifier> frameIdentifier, const String& method, const String& argumentsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completionHandler)
{
    auto apiName = makeString("webRequest."_s, method, "()"_s);
    RefPtr argumentsValue = JSON::Value::parseJSON(argumentsJSON);
    RefPtr arguments = argumentsValue ? argumentsValue->asObject() : nullptr;
    if (!arguments)
        return completionHandler(toWebExtensionError(apiName, nullString(), "invalid arguments"_s));
    auto requestIdentifier = parseInteger<uint64_t>(arguments->getString("requestId"_s));
    const auto* recent = requestIdentifier ? recentWebRequestHaiku(*requestIdentifier) : nullptr;
    // The extension must see the request: its host permission and private access.
    auto canAccess = [&] {
        if (!recent || (recent->isPrivate && !hasAccessToPrivateData()))
            return false;
        RefPtr tab = getTab(recent->page);
        return hasPermission(recent->url, tab.get());
    };

    if (method == "filterResponseData"_s) {
        // Manifest V2 needs webRequestBlocking, V3 also webRequestFilterResponse.
        bool needsFilterResponse = protect(extension())->supportsManifestVersion(3);
        if (!hasPermission(String { "webRequestBlocking"_s }) || (needsFilterResponse && !hasPermission(String { "webRequestFilterResponse"_s })))
            return completionHandler(toWebExtensionError(apiName, nullString(), "the \"webRequestBlocking\" permission (and in Manifest V3 \"webRequestFilterResponse\") is required"_s));
        RefPtr frame = frameIdentifier ? WebFrameProxy::webFrame(*frameIdentifier) : nullptr;
        if (!frame || !isURLForThisExtension(frame->url()))
            return completionHandler(toWebExtensionError(apiName, nullString(), "only the extension's own pages can filter responses"_s));
        auto filterIdentifier = arguments->getDouble("filterId"_s);
        if (!filterIdentifier || *filterIdentifier < 1 || !canAccess())
            return completionHandler("false"_s);
        RefPtr page = WebProcessProxy::webPage(recent->page);
        RefPtr networkProcess = page ? page->websiteDataStore().networkProcessIfExists() : nullptr;
        if (!networkProcess)
            return completionHandler("false"_s);
        // Sent before the reply of the blocking listener that made this call:
        // the filter is in place before the load continues.
        networkProcess->sendWithAsyncReply(Messages::NetworkProcess::AttachStreamFilterHaiku(*requestIdentifier, frame->process().coreProcessIdentifier(), static_cast<uint64_t>(*filterIdentifier)),
            [completionHandler = WTF::move(completionHandler)](bool attached) mutable {
                completionHandler(attached ? "true"_s : "false"_s);
            });
        return;
    }

    if (method == "getSecurityInfo"_s) {
        if (!hasPermission(String { "webRequestBlocking"_s }))
            return completionHandler(toWebExtensionError(apiName, nullString(), "the \"webRequestBlocking\" permission is required"_s));
        if (!canAccess())
            return completionHandler(toWebExtensionError(apiName, nullString(), "the request is not known (call it from a blocking onHeadersReceived listener)"_s));
        Ref result = JSON::Object::create();
        if (!recent->url.protocolIs("https"_s) && !recent->url.protocolIs("wss"_s)) {
            result->setString("state"_s, "insecure"_s);
            return completionHandler(result->toJSONString());
        }
        Ref certificates = JSON::Array::create();
#if USE(CURL)
        if (recent->certificateInfo) {
            auto& chain = recent->certificateInfo->certificateChain();
            result->setString("state"_s, recent->certificateInfo->verificationError() ? "broken"_s : "secure"_s);
            if (recent->certificateInfo->verificationError())
                result->setString("errorMessage"_s, recent->certificateInfo->verificationErrorDescription());
            bool wholeChain = arguments->getBoolean("certificateChain"_s).value_or(false);
            bool rawDER = arguments->getBoolean("rawDER"_s).value_or(false);
            for (size_t index = 0; index < chain.size() && (wholeChain || !index); ++index) {
                String issuer;
                if (index + 1 < chain.size()) {
                    WebCore::CertificateInfo next { 0, WebCore::CertificateInfo::CertificateChain { chain[index + 1] } };
                    if (auto summary = next.summary())
                        issuer = summary->subject;
                }
                certificates->pushObject(certificateDetails(chain[index], issuer, rawDER));
            }
        } else
            result->setString("state"_s, "secure"_s);
#else
        result->setString("state"_s, "secure"_s);
#endif
        result->setArray("certificates"_s, WTF::move(certificates));
        result->setBoolean("isExtendedValidation"_s, false);
        result->setBoolean("hsts"_s, false);
        result->setBoolean("hpkp"_s, false);
        return completionHandler(result->toJSONString());
    }

    completionHandler(toWebExtensionError(apiName, nullString(), "unknown method"_s));
}

} // namespace WebKit

#endif
