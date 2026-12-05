/*
 * Copyright (C) 2018 Apple Inc. All rights reserved.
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
#include "NetworkMDNSRegister.h"

#if ENABLE(WEB_RTC)

#include "Logging.h"
#include "NetworkConnectionToWebProcess.h"
#include <wtf/UUID.h>
#include <wtf/text/MakeString.h>

#if OS(DARWIN)
#include <wtf/darwin/DispatchExtras.h>
#endif

#if USE(SUMMIT) && OS(ANDROID)
#include "MDNSResponderSummit.h"
#endif

#if PLATFORM(HAIKU)
#include "MDNSResponderHaiku.h"
#include <Message.h>
#include <arpa/inet.h>
#include <wtf/MainThread.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/WorkQueue.h>
#include <wtf/text/CString.h>
#endif

namespace WebKit {

#define MDNS_RELEASE_LOG(fmt, ...) RELEASE_LOG(Network, "%p - NetworkMDNSRegister::" fmt, this, ##__VA_ARGS__)
#define MDNS_RELEASE_LOG_IN_CALLBACK(sessionID, fmt, ...) RELEASE_LOG(Network, "NetworkMDNSRegister callback - " fmt, ##__VA_ARGS__)

NetworkMDNSRegister::PendingRegistrationRequest::PendingRegistrationRequest(Ref<NetworkConnectionToWebProcess>&& connection, String&& name, String&& address, PAL::SessionID sessionID, CompletionHandler<void(const String&, std::optional<WebCore::MDNSRegisterError>)>&& completionHandler)
    : connection(WTF::move(connection))
    , name(WTF::move(name))
    , address(WTF::move(address))
    , sessionID(sessionID)
    , completionHandler(WTF::move(completionHandler))
{
}

#if !USE(GLIB)
NetworkMDNSRegister::NetworkMDNSRegister(NetworkConnectionToWebProcess& connection)
    : m_connection(connection)
{
}
#endif

#if PLATFORM(HAIKU)
// mdns_server (MDNSResponderHaiku.h) answers for a name until it is
// unregistered or this process is gone. The messages wait for its reply
// (starting it on demand takes a moment), so they are sent from a queue of
// their own, in order: a name is never unregistered before it is registered.
static WorkQueue& mdnsServerQueue()
{
    static NeverDestroyed<Ref<WorkQueue>> queue(WorkQueue::create("Summit mDNS registration"_s));
    return queue.get();
}

static status_t sendToMDNSServer(uint32 what, const UTF8CString& name, const UTF8CString& address)
{
    BMessenger server(mdnsServerSignature);
    if (!server.IsValid())
        return B_NAME_NOT_FOUND;
    BMessage request(what);
    request.AddString("name", name.legacyCStringPointer());
    if (!address.isNull())
        request.AddString("address", address.legacyCStringPointer());
    BMessage reply;
    status_t status = server.SendMessage(&request, &reply, 2000000, 5000000);
    if (status == B_OK)
        status = reply.GetInt32("status", B_ERROR);
    return status;
}

static void unregisterFromMDNSServer(const String& name)
{
    mdnsServerQueue().dispatch([name = makeUTF8CString(name)] {
        sendToMDNSServer(mdnsUnregisterNameMessage, name, UTF8CString { });
    });
}
#endif

#if !USE(GLIB)
#if PLATFORM(HAIKU)
NetworkMDNSRegister::~NetworkMDNSRegister()
{
    // The web process is gone: its names stop being answered now rather than
    // when the network process exits.
    for (auto& name : m_registeredNames.keys())
        unregisterFromMDNSServer(name);
}
#else
NetworkMDNSRegister::~NetworkMDNSRegister() = default;
#endif
#endif

void NetworkMDNSRegister::ref() const
{
    m_connection->ref();
}

void NetworkMDNSRegister::deref() const
{
    m_connection->deref();
}

String NetworkMDNSRegister::registeredAddress(const String& name) const
{
    return m_registeredNames.get(name);
}

#if ENABLE_MDNS
NODELETE static HashMap<NetworkMDNSRegister::PendingRegistrationRequestIdentifier, std::unique_ptr<NetworkMDNSRegister::PendingRegistrationRequest>>& pendingRegistrationRequestMap()
{
    static NeverDestroyed<HashMap<NetworkMDNSRegister::PendingRegistrationRequestIdentifier, std::unique_ptr<NetworkMDNSRegister::PendingRegistrationRequest>>> map;
    return map.get();
}

struct NetworkMDNSRegister::DNSServiceDeallocator {
    void operator()(DNSServiceRef service) const { DNSServiceRefDeallocate(service); }
};

void NetworkMDNSRegister::unregisterMDNSNames(WebCore::ScriptExecutionContextIdentifier documentIdentifier)
{
    m_services.remove(documentIdentifier);
    for (auto& name : m_perDocumentRegisteredNames.take(documentIdentifier))
        m_registeredNames.remove(name);
}

void NetworkMDNSRegister::closeAndForgetService(DNSServiceRef service)
{
    m_services.removeIf([service] (auto& iterator) {
        return iterator.value.get() == service;
    });
}

static void registerMDNSNameCallback(DNSServiceRef service, DNSRecordRef record, DNSServiceFlags, DNSServiceErrorType errorCode, void* context)
{
    auto request = pendingRegistrationRequestMap().take(NetworkMDNSRegister::PendingRegistrationRequestIdentifier(reinterpret_cast<uintptr_t>(context)));
    if (!request)
        return;

    MDNS_RELEASE_LOG_IN_CALLBACK(request->sessionID, "registerMDNSNameCallback with error %d", errorCode);

    if (errorCode) {
        protect(request->connection->mdnsRegister())->closeAndForgetService(service);
        request->completionHandler(request->name, WebCore::MDNSRegisterError::DNSSD);
        return;
    }
    request->completionHandler(request->name, { });
}

void NetworkMDNSRegister::registerMDNSName(WebCore::ScriptExecutionContextIdentifier documentIdentifier, const String& ipAddress, CompletionHandler<void(const String&, std::optional<WebCore::MDNSRegisterError>)>&& completionHandler)
{
    auto name = makeString(WTF::UUID::createVersion4(), ".local"_s);

    m_registeredNames.add(name, ipAddress);
    m_perDocumentRegisteredNames.ensure(documentIdentifier, [] {
        return Vector<String>();
    }).iterator->value.append(name);

    DNSServiceRef service;
    auto iterator = m_services.find(documentIdentifier);
    if (iterator == m_services.end()) {
        auto error = DNSServiceCreateConnection(&service);
        if (error) {
            MDNS_RELEASE_LOG("registerMDNSName DNSServiceCreateConnection error %d", error);
            return completionHandler(name, WebCore::MDNSRegisterError::DNSSD);
        }
        error = DNSServiceSetDispatchQueue(service, mainDispatchQueueSingleton());
        if (error) {
            MDNS_RELEASE_LOG("registerMDNSName DNSServiceCreateConnection error %d", error);
            return completionHandler(name, WebCore::MDNSRegisterError::DNSSD);
        }
        ASSERT(service);
        m_services.add(documentIdentifier, std::unique_ptr<_DNSServiceRef_t, DNSServiceDeallocator>(service));
    } else
        service = iterator->value.get();

    auto ip = inet_addr(makeUTF8CString(ipAddress).legacyCStringPointer());

    // FIXME: Add IPv6 support.
    if (ip == ( in_addr_t)(-1)) {
        MDNS_RELEASE_LOG("registerMDNSName inet_addr error");
        return completionHandler(name, WebCore::MDNSRegisterError::BadParameter);
    }

    auto identifier = PendingRegistrationRequestIdentifier::generate();
    Ref connection = m_connection.get();
    auto pendingRequest = makeUnique<PendingRegistrationRequest>(connection.get(), WTF::move(name), String { ipAddress }, sessionID(), WTF::move(completionHandler));
    auto addResult = pendingRegistrationRequestMap().add(identifier, WTF::move(pendingRequest));
    DNSRecordRef record { nullptr };
    auto error = DNSServiceRegisterRecord(service,
        &record,
#if HAVE(MDNS_FAST_REGISTRATION)
        kDNSServiceFlagsKnownUnique,
#else
        kDNSServiceFlagsUnique,
#endif
        0,
        makeUTF8CString(addResult.iterator->value->name).legacyCStringPointer(),
        kDNSServiceType_A,
        kDNSServiceClass_IN,
        4,
        &ip,
        0,
        registerMDNSNameCallback,
        reinterpret_cast<void*>(identifier.toUInt64()));
    if (error) {
        MDNS_RELEASE_LOG("registerMDNSName DNSServiceRegisterRecord error %d", error);
        m_services.remove(documentIdentifier);
        if (auto pendingRequest = pendingRegistrationRequestMap().take(identifier))
            pendingRequest->completionHandler(pendingRequest->name, WebCore::MDNSRegisterError::DNSSD);
        return;
    }
}

#else // ENABLE_MDNS

void NetworkMDNSRegister::unregisterMDNSNames(WebCore::ScriptExecutionContextIdentifier documentIdentifier)
{
    for (auto& name : m_perDocumentRegisteredNames.take(documentIdentifier)) {
#if PLATFORM(HAIKU)
        unregisterFromMDNSServer(name);
#elif USE(SUMMIT) && OS(ANDROID)
        MDNSResponderSummit::unregisterName(name);
#endif
        m_registeredNames.remove(name);
    }
}

#if PLATFORM(HAIKU)
void NetworkMDNSRegister::registerMDNSName(WebCore::ScriptExecutionContextIdentifier documentIdentifier, const String& ipAddress, CompletionHandler<void(const String&, std::optional<WebCore::MDNSRegisterError>)>&& completionHandler)
{
    auto name = makeString(WTF::UUID::createVersion4(), ".local"_s);

    // mdns_server answers A questions only. Like Cocoa, an IPv6 host
    // candidate gets a name that is not registered (libwebrtc still needs
    // one to finish gathering).
    auto address = makeUTF8CString(ipAddress);
    in_addr parsed;
    if (inet_pton(AF_INET, address.legacyCStringPointer(), &parsed) != 1 || !parsed.s_addr) {
        MDNS_RELEASE_LOG("registerMDNSName: not an IPv4 address");
        completionHandler(name, WebCore::MDNSRegisterError::BadParameter);
        return;
    }

    m_registeredNames.add(name, ipAddress);
    m_perDocumentRegisteredNames.ensure(documentIdentifier, [] {
        return Vector<String>();
    }).iterator->value.append(name);

    mdnsServerQueue().dispatch([name = name.isolatedCopy(), address = WTF::move(address), completionHandler = WTF::move(completionHandler)]() mutable {
        status_t status = sendToMDNSServer(mdnsRegisterNameMessage, makeUTF8CString(name), address);
        callOnMainRunLoop([name = WTF::move(name), status, completionHandler = WTF::move(completionHandler)]() mutable {
            if (status != B_OK) {
                RELEASE_LOG_ERROR(Network, "NetworkMDNSRegister: mdns_server did not register a name: %s", strerror(status));
                completionHandler(name, WebCore::MDNSRegisterError::DNSSD);
                return;
            }
            completionHandler(name, { });
        });
    });
}
#elif !USE(GLIB)
void NetworkMDNSRegister::registerMDNSName(WebCore::ScriptExecutionContextIdentifier documentIdentifier, const String& ipAddress, CompletionHandler<void(const String&, std::optional<WebCore::MDNSRegisterError>)>&& completionHandler)
{
    auto name = makeString(WTF::UUID::createVersion4(), ".local"_s);

    MDNS_RELEASE_LOG("registerMDNSName not implemented");
    completionHandler(name, WebCore::MDNSRegisterError::NotImplemented);
}
#endif // !USE(GLIB)
#endif // ENABLE_MDNS

PAL::SessionID NetworkMDNSRegister::sessionID() const
{
    return m_connection->sessionID();
}

std::optional<SharedPreferencesForWebProcess> NetworkMDNSRegister::sharedPreferencesForWebProcess() const
{
    auto* connectionToWebProcess = &m_connection.get();
    if (!connectionToWebProcess)
        return std::nullopt;

    return connectionToWebProcess->sharedPreferencesForWebProcess();
}

} // namespace WebKit

#undef MDNS_RELEASE_LOG
#undef MDNS_RELEASE_LOG_IN_CALLBACK

#endif // ENABLE(WEB_RTC)
