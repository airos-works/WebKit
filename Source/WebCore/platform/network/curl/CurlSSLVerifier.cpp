/*
 * Copyright (C) 2013 University of Szeged
 * Copyright (C) 2020 Sony Interactive Entertainment Inc.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 * notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 * notice, this list of conditions and the following disclaimer in the
 * documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY UNIVERSITY OF SZEGED ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "CurlSSLVerifier.h"
#include <wtf/TZoneMallocInlines.h>

#if USE(CURL)
#include "CurlContext.h"
#include "CurlSSLHandle.h"
#if USE(SUMMIT)
#include <openssl/pem.h>
#endif

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(x);

CurlSSLVerifier::CurlSSLVerifier(void* sslCtx)
{
    auto* ctx = static_cast<SSL_CTX*>(sslCtx);

    SSL_CTX_set_app_data(ctx, this);
    SSL_CTX_set_verify(ctx, SSL_CTX_get_verify_mode(ctx), verifyCallback);

#if !defined(LIBRESSL_VERSION_NUMBER)
    const auto& sslHandle = CurlContext::singleton().sslHandle();
    if (const auto& signatureAlgorithmsList = sslHandle.signatureAlgorithmsList(); !signatureAlgorithmsList.isNull())
        SSL_CTX_set1_sigalgs_list(ctx, signatureAlgorithmsList.data());
#endif
}

#if USE(SUMMIT)
CurlSSLVerifier::CurlSSLVerifier(void* sslCtx, const Vector<uint8_t>& pinnedLeafSHA256)
    : CurlSSLVerifier(sslCtx)
{
    m_pinnedLeafSHA256 = pinnedLeafSHA256;
}

static Vector<uint8_t> certificateSHA256Haiku(X509* certificate)
{
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned length = 0;
    if (!certificate || X509_digest(certificate, EVP_sha256(), digest, &length) != 1)
        return { };
    return Vector<uint8_t>(std::span<const uint8_t> { digest, length });
}

// The leaf as the UI process digests it for the user's decision (PEM or DER).
Vector<uint8_t> CurlSSLVerifier::leafSHA256Haiku(const CertificateInfo& certificateInfo)
{
    const auto& chain = certificateInfo.certificateChain();
    if (chain.isEmpty() || chain[0].isEmpty())
        return { };
    const auto& encoded = chain[0];
    X509* x509 = nullptr;
    if (BIO* bio = BIO_new_mem_buf(encoded.span().data(), encoded.size())) {
        x509 = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
        BIO_free(bio);
    }
    if (!x509) {
        const unsigned char* data = encoded.span().data();
        x509 = d2i_X509(nullptr, &data, encoded.size());
    }
    auto digest = certificateSHA256Haiku(x509);
    if (x509)
        X509_free(x509);
    return digest;
}
#endif

std::unique_ptr<WebCore::CertificateInfo> CurlSSLVerifier::createCertificateInfo(std::optional<long>&& verifyResult)
{
    if (!verifyResult)
        return nullptr;

    if (m_certificateChain.isEmpty())
        return nullptr;

    return makeUnique<CertificateInfo>(*verifyResult, WTF::move(m_certificateChain));
}

void CurlSSLVerifier::collectInfo(X509_STORE_CTX* ctx)
{
    if (!ctx)
        return;

    m_certificateChain = OpenSSL::createCertificateChain(ctx);
}

int CurlSSLVerifier::verifyCallback(int preverified, X509_STORE_CTX* ctx)
{
    auto ssl = static_cast<SSL*>(X509_STORE_CTX_get_ex_data(ctx, SSL_get_ex_data_X509_STORE_CTX_idx()));
    auto sslCtx = SSL_get_SSL_CTX(ssl);
    auto verifier = static_cast<CurlSSLVerifier*>(SSL_CTX_get_app_data(sslCtx));

    verifier->collectInfo(ctx);
#if USE(SUMMIT)
    // An accepted certificate: this exact leaf passes whatever is wrong with
    // it, any other certificate fails (and is put to the user again).
    if (!verifier->m_pinnedLeafSHA256.isEmpty()) {
        if (certificateSHA256Haiku(X509_STORE_CTX_get0_cert(ctx)) == verifier->m_pinnedLeafSHA256) {
            // Clear the error too: curl checks the final result after the handshake.
            X509_STORE_CTX_set_error(ctx, X509_V_OK);
            return 1;
        }
        X509_STORE_CTX_set_error(ctx, X509_V_ERR_CERT_REJECTED);
        return 0;
    }
#endif
    // whether the verification of the certificate in question was passed (preverified=1) or not (preverified=0)
    return preverified;
}

}
#endif
