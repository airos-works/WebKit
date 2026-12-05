/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>

namespace WebKit {
enum class WebExtensionCRXErrorHaiku : uint8_t { InvalidHeader, UnsupportedVersion, LimitExceeded, InvalidSignature, MissingDeveloperProof };
struct WebExtensionVerifiedCRXHaiku {
    size_t archiveOffset;
    std::string identifier;
};
// Verifies every CRX3 proof over the exact signed header and ZIP bytes, and
// requires a developer key whose SHA-256 prefix matches the signed ID. This
// authenticates package integrity/identity, not Chrome Web Store provenance.
std::expected<WebExtensionVerifiedCRXHaiku, WebExtensionCRXErrorHaiku> verifyWebExtensionCRXHaiku(std::span<const uint8_t>);

// Firefox's add-on signature over an unpacked XPI (Mozilla's PKCS #7 one in
// META-INF): Unsigned without it; Verified when the signature chains to
// Mozilla's add-on root (root-ca-production-amo), META-INF/mozilla.sf holds
// the digest of manifest.mf, and manifest.mf the digest of every other file
// and of no missing one; else Invalid, with the reason. signer is the signing
// certificate's common name: the add-on's ID.
struct WebExtensionXPISignatureHaiku {
    enum class Status : uint8_t { Unsigned, Verified, Invalid };
    Status status { Status::Unsigned };
    std::string signer;
    std::string error;
};
WebExtensionXPISignatureHaiku verifyWebExtensionXPISignatureHaiku(const std::string& directory);
}
