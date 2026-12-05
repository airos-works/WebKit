/*
 * Copyright (C) 2017 Sony Interactive Entertainment Inc.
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
#include "NetworkProcess.h"

#include "NetworkCache.h"
#include "NetworkProcessCreationParameters.h"
#include "NetworkSessionCurl.h"
#include "NetworkStorageSession.h"
#include <WebCore/CurlContext.h>
#if PLATFORM(HAIKU) && USE(SUMMIT)
#include <WebCore/CurlCloakedTrackersHaiku.h>
#endif
#include <WebCore/NotImplemented.h>
#include <wtf/CallbackAggregator.h>

namespace WebKit {

using namespace WebCore;

void NetworkProcess::platformInitializeNetworkProcess(const NetworkProcessCreationParameters&)
{
}

void NetworkProcess::allowSpecificHTTPSCertificateForHost(PAL::SessionID, const CertificateInfo& certificateInfo, const String& host)
{
    notImplemented();
}

void NetworkProcess::clearDiskCache(WallTime modifiedSince, CompletionHandler<void()>&& completionHandler)
{
    auto aggregator = CallbackAggregator::create(WTF::move(completionHandler));
    forEachNetworkSession([modifiedSince, &aggregator](NetworkSession& session) {
        if (auto* cache = session.cache())
            cache->clear(modifiedSince, [aggregator] () { });
    });
}

void NetworkProcess::platformTerminate()
{
    notImplemented();
}

void NetworkProcess::setNetworkProxySettings(PAL::SessionID sessionID, WebCore::CurlProxySettings&& settings)
{
    if (auto* networkStorageSession = storageSession(sessionID))
        networkStorageSession->setProxySettings(settings);
    else
        ASSERT_NOT_REACHED();
}

#if PLATFORM(HAIKU) && USE(SUMMIT)
void NetworkProcess::setCloakedTrackerHostsHaiku(Vector<String>&& hosts)
{
    WebCore::CloakedTrackersHaiku::setHosts(WTF::move(hosts));
}

void NetworkProcess::setNetworkSettingsHaiku(PAL::SessionID sessionID, String&& json)
{
    if (json.isEmpty())
        m_networkSettingsHaiku.remove(sessionID);
    else
        m_networkSettingsHaiku.set(sessionID, WebCore::CurlNetworkSettingsHaiku::create(sessionID.toUInt64(), sessionID == PAL::SessionID::defaultSessionID(), json));
    // DNS prefetch and push subscriptions follow the profile's session (the
    // application marks it: Summit's profile is not WebKit's default session).
    if (auto settings = networkSettingsHaiku(sessionID); settings && settings->isProcessDefaultHaiku())
        WebCore::CurlNetworkSettingsHaiku::setProcessDefaultHaiku(WTF::move(settings));
    // Connections, TLS tickets and lookups made under the old settings (a
    // proxy, the system resolver) are not reused under the new ones.
    WebCore::CurlPartitionShareHaiku::forgetSession(sessionID.toUInt64());
    WebCore::CurlContext::singleton().forgetHttp3OriginsHaiku(sessionID.toUInt64());
    bool partitions = false;
    for (auto& settings : m_networkSettingsHaiku.values())
        partitions |= settings && settings->partitionsNetworkState();
    WebCore::CurlNetworkSettingsHaiku::setAnyPartitioningHaiku(partitions);
}
#endif

} // namespace WebKit
