/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionCRXHaiku.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <optional>
#include <filesystem>
#include <fstream>
#include <map>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/pkcs7.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <sstream>
#include <vector>

namespace WebKit {
namespace {
using Bytes = std::span<const uint8_t>;
using Error = WebExtensionCRXErrorHaiku;
constexpr size_t maximumHeaderBytes = 1024 * 1024;
constexpr size_t maximumProofs = 64;
constexpr size_t maximumKeyBytes = 16 * 1024;
constexpr size_t maximumSignatureBytes = 16 * 1024;

uint32_t littleEndian32(Bytes bytes)
{
    return uint32_t(bytes[0]) | uint32_t(bytes[1]) << 8 | uint32_t(bytes[2]) << 16 | uint32_t(bytes[3]) << 24;
}
struct Field { uint32_t number; unsigned wire; Bytes bytes; };
// A bounded protobuf wire reader. Preserve signed_header_data byte-for-byte;
// never reserialize it. Unknown fields, groups and repeated singular fields
// retain protobuf behavior, with a depth limit for unknown nested groups.
class Reader {
public:
    explicit Reader(Bytes input) : m_bytes(input) { }
    bool done() const { return m_bytes.empty(); }
    bool next(Field& field)
    {
        uint64_t tag;
        if (!varint(tag) || tag > std::numeric_limits<uint32_t>::max() || !(tag >> 3))
            return false;
        field = { static_cast<uint32_t>(tag >> 3), static_cast<unsigned>(tag & 7), { } };
        return consume(field, 0);
    }
private:
    bool varint(uint64_t& value)
    {
        value = 0;
        for (unsigned index = 0; index < 10; ++index) {
            if (m_bytes.empty()) return false;
            auto byte = m_bytes.front(); m_bytes = m_bytes.subspan(1);
            if (index == 9 && byte > 1) return false;
            value |= uint64_t(byte & 127) << (index * 7);
            if (!(byte & 128)) return true;
        }
        return false;
    }
    bool consume(Field& field, unsigned depth)
    {
        uint64_t length = 0;
        switch (field.wire) {
        case 0: return varint(length);
        case 1: length = 8; break;
        case 2: if (!varint(length)) return false; break;
        case 3: {
            if (depth >= 64) return false;
            while (!m_bytes.empty()) {
                uint64_t tag;
                if (!varint(tag) || tag > std::numeric_limits<uint32_t>::max() || !(tag >> 3)) return false;
                Field child { static_cast<uint32_t>(tag >> 3), static_cast<unsigned>(tag & 7), { } };
                if (child.wire == 4) return child.number == field.number;
                if (!consume(child, depth + 1)) return false;
            }
            return false;
        }
        case 5: length = 4; break;
        default: return false;
        }
        if (length > m_bytes.size()) return false;
        field.bytes = m_bytes.first(static_cast<size_t>(length));
        m_bytes = m_bytes.subspan(static_cast<size_t>(length));
        return true;
    }
    Bytes m_bytes;
};
struct Proof { unsigned algorithm; Bytes key; Bytes signature; };
std::expected<Proof, Error> parseProof(unsigned algorithm, Bytes bytes)
{
    Proof result { algorithm, { }, { } };
    Reader reader(bytes);
    while (!reader.done()) {
        Field field;
        if (!reader.next(field)) return std::unexpected(Error::InvalidHeader);
        if (field.wire != 2) continue;
        if (field.number == 1) result.key = field.bytes;
        if (field.number == 2) result.signature = field.bytes;
    }
    if (result.key.empty() || result.signature.empty()) return std::unexpected(Error::InvalidHeader);
    if (result.key.size() > maximumKeyBytes || result.signature.size() > maximumSignatureBytes) return std::unexpected(Error::LimitExceeded);
    return result;
}
bool verify(const Proof& proof, Bytes signedHeader, Bytes archive)
{
    const auto* pointer = proof.key.data();
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(d2i_PUBKEY(nullptr, &pointer, static_cast<long>(proof.key.size())), EVP_PKEY_free);
    if (!key || pointer != proof.key.data() + proof.key.size()) return false;
    if ((proof.algorithm == 2 && EVP_PKEY_base_id(key.get()) != EVP_PKEY_RSA)
        || (proof.algorithm == 3 && EVP_PKEY_base_id(key.get()) != EVP_PKEY_EC)) return false;
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    EVP_PKEY_CTX* keyContext = nullptr;
    if (!context || EVP_DigestVerifyInit(context.get(), &keyContext, EVP_sha256(), nullptr, key.get()) != 1) return false;
    // Chromium's implementation uses PKCS#1 v1.5, despite the old PSS comment
    // in crx3.proto. Do not guess the algorithm from that comment.
    if (proof.algorithm == 2 && EVP_PKEY_CTX_set_rsa_padding(keyContext, RSA_PKCS1_PADDING) != 1) return false;
    static constexpr char prefix[] = "CRX3 SignedData"; // Include the terminating NUL.
    auto size = static_cast<uint32_t>(signedHeader.size());
    std::array<uint8_t, 4> length { uint8_t(size), uint8_t(size >> 8), uint8_t(size >> 16), uint8_t(size >> 24) };
    return EVP_DigestVerifyUpdate(context.get(), prefix, sizeof(prefix)) == 1
        && EVP_DigestVerifyUpdate(context.get(), length.data(), length.size()) == 1
        && EVP_DigestVerifyUpdate(context.get(), signedHeader.data(), signedHeader.size()) == 1
        && EVP_DigestVerifyUpdate(context.get(), archive.data(), archive.size()) == 1
        && EVP_DigestVerifyFinal(context.get(), proof.signature.data(), proof.signature.size()) == 1;
}
}

namespace {
// The extension ID: the first 16 bytes of the key's SHA-256, as letters a-p.
std::optional<std::string> identifierForKey(Bytes key)
{
    std::array<uint8_t, EVP_MAX_MD_SIZE> hash;
    unsigned size = 0;
    if (EVP_Digest(key.data(), key.size(), hash.data(), &size, EVP_sha256(), nullptr) != 1 || size != 32)
        return std::nullopt;
    std::string name;
    for (size_t index = 0; index < 16; ++index) {
        name += static_cast<char>('a' + (hash[index] >> 4));
        name += static_cast<char>('a' + (hash[index] & 15));
    }
    return name;
}

// CRX2 (Chrome before 2019): the developer's RSA key and its PKCS #1 v1.5
// SHA-1 signature over the ZIP, which follows them
// (https://chromium.googlesource.com/chromium/src/+/refs/tags/64.0.3282.0/components/crx_file/crx_file.h).
std::expected<WebExtensionVerifiedCRXHaiku, Error> verifyCRX2(Bytes bytes)
{
    if (bytes.size() < 16) return std::unexpected(Error::InvalidHeader);
    size_t keySize = littleEndian32(bytes.subspan(8, 4)), signatureSize = littleEndian32(bytes.subspan(12, 4));
    if (keySize > maximumKeyBytes || signatureSize > maximumSignatureBytes) return std::unexpected(Error::LimitExceeded);
    if (!keySize || !signatureSize || keySize + signatureSize > bytes.size() - 16) return std::unexpected(Error::InvalidHeader);
    Bytes keyBytes = bytes.subspan(16, keySize), signature = bytes.subspan(16 + keySize, signatureSize);
    size_t archiveOffset = 16 + keySize + signatureSize;
    auto archive = bytes.subspan(archiveOffset);
    if (archive.size() < 4 || archive[0] != 'P' || archive[1] != 'K') return std::unexpected(Error::InvalidHeader);
    const auto* pointer = keyBytes.data();
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(d2i_PUBKEY(nullptr, &pointer, static_cast<long>(keyBytes.size())), EVP_PKEY_free);
    if (!key || pointer != keyBytes.data() + keyBytes.size() || EVP_PKEY_base_id(key.get()) != EVP_PKEY_RSA)
        return std::unexpected(Error::InvalidSignature);
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    EVP_PKEY_CTX* keyContext = nullptr;
    if (!context || EVP_DigestVerifyInit(context.get(), &keyContext, EVP_sha1(), nullptr, key.get()) != 1
        || EVP_PKEY_CTX_set_rsa_padding(keyContext, RSA_PKCS1_PADDING) != 1
        || EVP_DigestVerifyUpdate(context.get(), archive.data(), archive.size()) != 1
        || EVP_DigestVerifyFinal(context.get(), signature.data(), signature.size()) != 1)
        return std::unexpected(Error::InvalidSignature);
    auto name = identifierForKey(keyBytes);
    if (!name) return std::unexpected(Error::InvalidSignature);
    return WebExtensionVerifiedCRXHaiku { archiveOffset, std::move(*name) };
}
}

std::expected<WebExtensionVerifiedCRXHaiku, WebExtensionCRXErrorHaiku> verifyWebExtensionCRXHaiku(std::span<const uint8_t> bytes)
{
    if (bytes.size() < 12 || !std::equal(bytes.begin(), bytes.begin() + 4, "Cr24")) return std::unexpected(Error::InvalidHeader);
    if (littleEndian32(bytes.subspan(4, 4)) == 2) return verifyCRX2(bytes);
    if (littleEndian32(bytes.subspan(4, 4)) != 3) return std::unexpected(Error::UnsupportedVersion);
    size_t headerSize = littleEndian32(bytes.subspan(8, 4));
    if (headerSize > maximumHeaderBytes) return std::unexpected(Error::LimitExceeded);
    if (headerSize > bytes.size() - 12) return std::unexpected(Error::InvalidHeader);
    auto header = bytes.subspan(12, headerSize);
    auto archive = bytes.subspan(12 + headerSize);
    if (archive.size() < 4 || archive[0] != 'P' || archive[1] != 'K'
        || !((archive[2] == 3 && archive[3] == 4) || (archive[2] == 5 && archive[3] == 6))) return std::unexpected(Error::InvalidHeader);
    Bytes signedHeader;
    std::vector<Proof> proofs;
    Reader reader(header);
    while (!reader.done()) {
        Field field;
        if (!reader.next(field)) return std::unexpected(Error::InvalidHeader);
        if (field.wire != 2) continue;
        if (field.number == 10000) signedHeader = field.bytes;
        if (field.number != 2 && field.number != 3) continue;
        if (proofs.size() >= maximumProofs) return std::unexpected(Error::LimitExceeded);
        auto proof = parseProof(field.number, field.bytes);
        if (!proof) return std::unexpected(proof.error());
        proofs.push_back(*proof);
    }
    Bytes identifier;
    Reader signedReader(signedHeader);
    while (!signedReader.done()) {
        Field field;
        if (!signedReader.next(field)) return std::unexpected(Error::InvalidHeader);
        if (field.number == 1 && field.wire == 2) identifier = field.bytes;
    }
    if (identifier.size() != 16) return std::unexpected(Error::InvalidHeader);
    bool developer = false;
    for (const auto& proof : proofs) {
        std::array<uint8_t, EVP_MAX_MD_SIZE> hash;
        unsigned size = 0;
        if (EVP_Digest(proof.key.data(), proof.key.size(), hash.data(), &size, EVP_sha256(), nullptr) != 1 || size != 32)
            return std::unexpected(Error::InvalidSignature);
        developer |= std::equal(identifier.begin(), identifier.end(), hash.begin());
        if (!verify(proof, signedHeader, archive)) return std::unexpected(Error::InvalidSignature);
    }
    if (!developer) return std::unexpected(Error::MissingDeveloperProof);
    std::string name;
    for (auto byte : identifier) {
        name += static_cast<char>('a' + (byte >> 4)); name += static_cast<char>('a' + (byte & 15));
    }
    return WebExtensionVerifiedCRXHaiku { 12 + headerSize, std::move(name) };
}

namespace {
// Mozilla's add-on signing root (Firefox's security/manager/ssl/addons-public.pem).
constexpr const char* mozillaAddonsRoot =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIGZTCCBE2gAwIBAgIBATANBgkqhkiG9w0BAQwFADB9MQswCQYDVQQGEwJVUzEc\n"
    "MBoGA1UEChMTTW96aWxsYSBDb3Jwb3JhdGlvbjEvMC0GA1UECxMmTW96aWxsYSBB\n"
    "TU8gUHJvZHVjdGlvbiBTaWduaW5nIFNlcnZpY2UxHzAdBgNVBAMTFnJvb3QtY2Et\n"
    "cHJvZHVjdGlvbi1hbW8wIhgPMjAyNDAyMDEwMDAwMDBaGA8yMjAwMTIwMzAwMDAw\n"
    "MFowfTELMAkGA1UEBhMCVVMxHDAaBgNVBAoTE01vemlsbGEgQ29ycG9yYXRpb24x\n"
    "LzAtBgNVBAsTJk1vemlsbGEgQU1PIFByb2R1Y3Rpb24gU2lnbmluZyBTZXJ2aWNl\n"
    "MR8wHQYDVQQDExZyb290LWNhLXByb2R1Y3Rpb24tYW1vMIICIDANBgkqhkiG9w0B\n"
    "AQEFAAOCAg0AMIICCAKCAgEAtLth11268Mt+vjD3in+Y4KAEjHzDc+5iVgXnCYL5\n"
    "U3+IRyWy8zD7CFGrsyPRhKS3x3WesM0shTm+ADPg9ZsQFobmSdzAwCTn9wdUbOkK\n"
    "Kx65fKqpTbTxqnqZ6TSXC6OybEqqhNzVJu9jIKiB0YE0bKlLPuyyDxnu9utlPjf0\n"
    "9Cz2FS3uK2dkQx6GmYWGO2vfuPZhziP4NmBQfvcmYxPl3aZU9pAYAOD/HW+4uyNL\n"
    "SIuG9AdDesvTIS/gkWScsXRXtsAcpCV9eC7IXirDNWsx42Tuekija1vFQCUy5KUc\n"
    "QprIk69PH5z8gypmnmdAbbLoInHYqXGaV64iBprGWyNdqucrsI0hC3ZA1elGo6Np\n"
    "/tsLObl6z9+Nl+9VoloQv3ReXc9SyrYwXZlJMWkDDj/7obVxCga2aNaLpw0UMdY+\n"
    "/kpEOARMIwd0hLa+1w1hjnDiJKCWVjwAnwSwtzyQgVo0wMgZbndAuZ9wsva3oAAJ\n"
    "ziKiNbdehlNpWkYe3pSe4D0TYEIMC13mXBccOsL8ohHJgozhEOjzPFEI7YTrCpbM\n"
    "zIZSsL48jhg6M7ZKkgcv7/gLMezltkO65VXymqy9JkRGXUjH6Mt804LTFQjNL4TZ\n"
    "es3L3+RzTaKaBHYOcrl6NnIWdadSfqvOm9BuciUTHk9vojlWNhEN+7R66lFEZ3As\n"
    "uLsCAQOjge0wgeowDAYDVR0TBAUwAwEB/zAOBgNVHQ8BAf8EBAMCAQYwFgYDVR0l\n"
    "AQH/BAwwCgYIKwYBBQUHAwMwHQYDVR0OBBYEFLO86lh0q+FueCqyq5wjHqhjLJe3\n"
    "MIGSBgNVHSMEgYowgYehgYGkfzB9MQswCQYDVQQGEwJVUzEcMBoGA1UEChMTTW96\n"
    "aWxsYSBDb3Jwb3JhdGlvbjEvMC0GA1UECxMmTW96aWxsYSBBTU8gUHJvZHVjdGlv\n"
    "biBTaWduaW5nIFNlcnZpY2UxHzAdBgNVBAMTFnJvb3QtY2EtcHJvZHVjdGlvbi1h\n"
    "bW+CAQEwDQYJKoZIhvcNAQEMBQADggIBAAAJuN23qDiyAZ8y9DhqTfIfdYBXC7jg\n"
    "f7p5DNCj6mcfLxCMLuSvLljYWm0IfHYs5W0lnQgm8+N0m3SAjQd18AzWfXNklFjZ\n"
    "1EcP8MRU/keFEk9SmeHZhP916jQfqQvB45w4QwPcJG0nPkWsYzceqD3uL5g2g4Jg\n"
    "gk+WYWmtE4eeM2BX6cT0itMErYKWei3SF09TdrCX+XpHMixg4nnDdsGe9wxc8F/o\n"
    "diQ48f/7AZo06moMyZvIH4PPcVt0osAU18fLO0RrVJkupMraxbM1XXL1UwJlyV+p\n"
    "kvJutX2xBB1f1BA3xPl3NlQneaLIm3JFsw0r7t0z0n1shC6xCi4+t3Fh6Z38CnbS\n"
    "WwAe5rA2OCQYMjsehxRK9BhmDCG8U65GVd9t8nV4iEJFTrjntBDEFtVD5s4Qnlyv\n"
    "OUrWd2du4dLCs+WW2E6+R7jZtrsIqFD6qwCLqcgBgC9CM9UgHeUBOixmZLBKCNDE\n"
    "N1sRkmcVwXcCl5btdgVVq74Mgsd38xsmYuFoMi6nbDLllm6T2ql8LZExyX2i/vo0\n"
    "pxhEVRaFwj1J1r3TRNXksjdqFcgpNCMf2FRbjDGtVLXRVG0DCCGRayigKgdH78qM\n"
    "HpdXrbaTDFsfMLTAMnGFnqOZMuMobNJS5M6/vqdepoC8L7xmI5dQgW8YGyymr8DP\n"
    "gchMof0tylgn\n"
    "-----END CERTIFICATE-----\n";
constexpr size_t maximumSignatureFileBytes = 4 * 1024 * 1024;

std::optional<std::string> readSmallFile(const std::filesystem::path& path)
{
    std::error_code error;
    auto size = std::filesystem::file_size(path, error);
    if (error || size > maximumSignatureFileBytes)
        return std::nullopt;
    std::ifstream stream(path, std::ios::binary);
    std::string contents(size, '\0');
    if (!stream.read(contents.data(), static_cast<std::streamsize>(size)))
        return std::nullopt;
    return contents;
}

std::string base64(std::span<const unsigned char> bytes)
{
    std::string encoded(4 * ((bytes.size() + 2) / 3) + 1, '\0');
    int length = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(encoded.data()), bytes.data(), static_cast<int>(bytes.size()));
    encoded.resize(length > 0 ? length : 0);
    return encoded;
}

std::optional<std::string> digestBase64(std::istream& stream, const EVP_MD* algorithm)
{
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!context || EVP_DigestInit_ex(context.get(), algorithm, nullptr) != 1)
        return std::nullopt;
    std::array<char, 65536> buffer;
    while (stream) {
        stream.read(buffer.data(), buffer.size());
        if (stream.gcount() > 0 && EVP_DigestUpdate(context.get(), buffer.data(), static_cast<size_t>(stream.gcount())) != 1)
            return std::nullopt;
    }
    if (stream.bad())
        return std::nullopt;
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest;
    unsigned length = 0;
    if (EVP_DigestFinal_ex(context.get(), digest.data(), &length) != 1)
        return std::nullopt;
    return base64({ digest.data(), length });
}

// A JAR manifest's sections: lines of "Key: value", a line starting with a
// space continuing the one before, sections separated by blank lines.
std::vector<std::map<std::string, std::string>> manifestSections(const std::string& text)
{
    std::vector<std::map<std::string, std::string>> sections(1);
    std::vector<std::string> lines;
    std::istringstream stream(text);
    for (std::string line; std::getline(stream, line);) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (!line.empty() && line[0] == ' ' && !lines.empty() && !lines.back().empty())
            lines.back() += line.substr(1);
        else
            lines.push_back(line);
    }
    for (auto& line : lines) {
        if (line.empty()) {
            if (!sections.back().empty())
                sections.emplace_back();
            continue;
        }
        auto colon = line.find(": ");
        if (colon != std::string::npos)
            sections.back()[line.substr(0, colon)] = line.substr(colon + 2);
    }
    if (sections.back().empty())
        sections.pop_back();
    return sections;
}
}

WebExtensionXPISignatureHaiku verifyWebExtensionXPISignatureHaiku(const std::string& directory)
{
    using Status = WebExtensionXPISignatureHaiku::Status;
    namespace fs = std::filesystem;
    WebExtensionXPISignatureHaiku result;
    const fs::path root(directory);
    const fs::path metaInf = root / "META-INF";
    std::error_code error;
    if (!fs::exists(metaInf / "mozilla.rsa", error))
        return result;
    auto invalid = [&](std::string reason) {
        result.status = Status::Invalid;
        result.error = std::move(reason);
        return result;
    };
    auto signature = readSmallFile(metaInf / "mozilla.rsa");
    auto signatureFile = readSmallFile(metaInf / "mozilla.sf");
    auto manifest = readSmallFile(metaInf / "manifest.mf");
    if (!signature || !signatureFile || !manifest)
        return invalid("META-INF/mozilla.rsa, mozilla.sf or manifest.mf is missing or too large");

    // The PKCS #7 signature over mozilla.sf, chaining to Mozilla's root (its
    // certificates carry the intermediate).
    const unsigned char* signatureBytes = reinterpret_cast<const unsigned char*>(signature->data());
    std::unique_ptr<PKCS7, decltype(&PKCS7_free)> pkcs7(d2i_PKCS7(nullptr, &signatureBytes, static_cast<long>(signature->size())), PKCS7_free);
    std::unique_ptr<BIO, decltype(&BIO_free)> rootBIO(BIO_new_mem_buf(mozillaAddonsRoot, -1), BIO_free);
    std::unique_ptr<X509, decltype(&X509_free)> rootCertificate(rootBIO ? PEM_read_bio_X509(rootBIO.get(), nullptr, nullptr, nullptr) : nullptr, X509_free);
    std::unique_ptr<X509_STORE, decltype(&X509_STORE_free)> store(X509_STORE_new(), X509_STORE_free);
    if (!pkcs7 || !rootCertificate || !store || X509_STORE_add_cert(store.get(), rootCertificate.get()) != 1)
        return invalid("the PKCS #7 signature could not be read");
    // Add-on certificates carry no extended key usage for e-mail or code.
    X509_STORE_set_purpose(store.get(), X509_PURPOSE_ANY);
    // As Firefox (AppSignatureVerification.cpp, bug 1267318): Mozilla signs
    // every add-on itself, so an expired (or not yet valid) certificate does
    // not make a signature invalid; uBlock Origin 1.14's of 2017 expired in 2022.
    X509_STORE_set_flags(store.get(), X509_V_FLAG_NO_CHECK_TIME);
    std::unique_ptr<BIO, decltype(&BIO_free)> content(BIO_new_mem_buf(signatureFile->data(), static_cast<int>(signatureFile->size())), BIO_free);
    if (!content || PKCS7_verify(pkcs7.get(), nullptr, store.get(), content.get(), nullptr, PKCS7_BINARY) != 1)
        return invalid("the signature does not verify against Mozilla's add-on root");
    auto freeSigners = [](STACK_OF(X509)* stack) { sk_X509_free(stack); };
    std::unique_ptr<STACK_OF(X509), decltype(freeSigners)> signers(PKCS7_get0_signers(pkcs7.get(), nullptr, 0), freeSigners);
    if (!signers || sk_X509_num(signers.get()) != 1)
        return invalid("the signature has no single signer");
    std::array<char, 256> commonName { };
    if (X509_NAME_get_text_by_NID(X509_get_subject_name(sk_X509_value(signers.get(), 0)), NID_commonName, commonName.data(), commonName.size()) <= 0)
        return invalid("the signing certificate has no common name");

    // mozilla.sf holds manifest.mf's digest: SHA-256, or SHA-1 in packages
    // signed before 2019 (Firefox uses the algorithm of the signer, SHA-256
    // when there is one; the files name the same one).
    auto signatureSections = manifestSections(*signatureFile);
    if (signatureSections.empty())
        return invalid("META-INF/mozilla.sf is empty");
    const bool sha256 = signatureSections[0].contains("SHA256-Digest-Manifest");
    const EVP_MD* algorithm = sha256 ? EVP_sha256() : EVP_sha1();
    const std::string prefix = sha256 ? "SHA256" : "SHA1";
    std::istringstream manifestStream(*manifest);
    auto manifestDigest = digestBase64(manifestStream, algorithm);
    if (!manifestDigest || signatureSections[0][prefix + "-Digest-Manifest"] != *manifestDigest)
        return invalid("META-INF/mozilla.sf does not hold manifest.mf's digest");

    // manifest.mf: every file but the signature's own, each digest matching.
    std::map<std::string, std::string> digests;
    for (auto& section : manifestSections(*manifest)) {
        auto name = section.find("Name");
        if (name == section.end())
            continue;
        auto digest = section.find(prefix + "-Digest");
        if (digest == section.end())
            return invalid("manifest.mf has no " + prefix + " digest for " + name->second);
        digests[name->second] = digest->second;
    }
    size_t checked = 0;
    for (auto iterator = fs::recursive_directory_iterator(root, error); !error && iterator != fs::recursive_directory_iterator(); iterator.increment(error)) {
        if (!iterator->is_regular_file(error))
            continue;
        auto relative = fs::relative(iterator->path(), root, error).generic_string();
        if (relative == "META-INF/mozilla.rsa" || relative == "META-INF/mozilla.sf" || relative == "META-INF/manifest.mf")
            continue;
        auto expected = digests.find(relative);
        // Newer packages list their COSE signature here as well; older ones not.
        if (expected == digests.end() && (relative == "META-INF/cose.manifest" || relative == "META-INF/cose.sig"))
            continue;
        if (expected == digests.end())
            return invalid(relative + " is not signed");
        std::ifstream stream(iterator->path(), std::ios::binary);
        auto digest = digestBase64(stream, algorithm);
        if (!digest || *digest != expected->second)
            return invalid(relative + " does not match its signed digest");
        ++checked;
    }
    if (error)
        return invalid("the package's files could not be listed");
    if (checked != digests.size())
        return invalid("a signed file is missing from the package");
    result.status = Status::Verified;
    result.signer = commonName.data();
    return result;
}
}
#endif
