/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#include "config.h"
#include "SummitFingerprinting.h"

#include "ScriptTrackingPrivacyFilter.h"
#include "WebProcessMessages.h"
#include "WebProcessPool.h"
#include <WebCore/RegistrableDomain.h>
#include <limits>
#include <pal/crypto/CryptoDigest.h>
#include <span>
#include <wtf/CryptographicallyRandomNumber.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/URL.h>
#include <wtf/text/CString.h>

namespace WebKit {

SummitFingerprintingSecret makeSummitFingerprintingSecret()
{
    SummitFingerprintingSecret secret;
    cryptographicallyRandomValues(std::span { secret });
    return secret;
}

uint64_t summitFingerprintingSalt(const SummitFingerprintingSecret& secret, const URL& url)
{
    auto host = url.host().toString();
    WebCore::RegistrableDomain domain { url };
    auto site = makeUTF8CString((domain.isEmpty() ? host : domain.string()).convertToASCIILowercase());

    // HMAC-SHA256 (RFC 2104) of the site, keyed by the context's secret.
    constexpr size_t blockSize = 64;
    std::array<uint8_t, blockSize> innerPad;
    std::array<uint8_t, blockSize> outerPad;
    innerPad.fill(0x36);
    outerPad.fill(0x5c);
    for (size_t i = 0; i < secret.size(); ++i) {
        innerPad[i] ^= secret[i];
        outerPad[i] ^= secret[i];
    }
    auto inner = PAL::Crypto::CryptoDigest::create(PAL::Crypto::CryptoDigest::Algorithm::SHA_256);
    inner->addBytes(std::span<const uint8_t> { innerPad });
    inner->addBytes(byteCast<uint8_t>(site.span()));
    auto innerHash = inner->computeHash();
    auto outer = PAL::Crypto::CryptoDigest::create(PAL::Crypto::CryptoDigest::Algorithm::SHA_256);
    outer->addBytes(std::span<const uint8_t> { outerPad });
    outer->addBytes(innerHash.span());
    auto hash = outer->computeHash();
    uint64_t salt = 0;
    for (size_t i = 0; i < sizeof(uint64_t) && i < hash.size(); ++i)
        salt = (salt << 8) | hash[i];
    // 0 means "testing" to the canvas noise (no noise), and int64_t's
    // maximum is the canvas's "no salt" marker.
    if (!salt || salt == static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
        salt = 1;
    return salt;
}

static ScriptTrackingPrivacyRules& scriptRules()
{
    static NeverDestroyed<ScriptTrackingPrivacyRules> rules;
    return rules;
}

void setSummitFingerprintingScriptHosts(const Vector<String>& sites)
{
    ASSERT(RunLoop::isMain());
    ScriptTrackingPrivacyRules rules;
    for (auto& host : sites) {
        auto site = host.trim(isASCIIWhitespace<char16_t>).convertToASCIILowercase();
        if (!site.isEmpty())
            rules.thirdPartyTopDomains.append({ WTF::move(site), { } });
    }
    scriptRules() = rules;
    // An empty list leaves a web process's filter as it was: none matches
    // a host that is not a site, so send that instead.
    if (rules.isEmpty())
        rules.thirdPartyTopDomains.append({ "invalid."_s, { } });
    for (auto& pool : WebProcessPool::allProcessPools())
        pool->sendToAllProcesses(Messages::WebProcess::UpdateScriptTrackingPrivacyFilter(rules));
}

ScriptTrackingPrivacyRules summitFingerprintingScriptRules()
{
    ASSERT(RunLoop::isMain());
    return scriptRules();
}

} // namespace WebKit
