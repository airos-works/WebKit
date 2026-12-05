/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "HidConnection.h"

#if ENABLE(WEB_AUTHN) && PLATFORM(HAIKU)

#include "HIDDeviceHaiku.h"
#include <WebCore/FidoConstants.h>
#include <atomic>
#include <chrono>
#include <semaphore>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>

namespace WebKit {
using namespace fido;

namespace {

// The open keys, by the identifier their input handler was given; main
// thread only.
HashMap<uint64_t, WeakPtr<HidConnection>>& liveConnectionsHaiku()
{
    static NeverDestroyed<HashMap<uint64_t, WeakPtr<HidConnection>>> connections;
    return connections.get();
}

// How long sendSync() waits for its report (CTAPHID_CANCEL) to go out. It
// runs on the main thread, as upstream's IOHIDDeviceSetReport does.
constexpr auto syncSendDeadline = std::chrono::milliseconds(250);

} // namespace

uint64_t HidConnection::nextIdentifier()
{
    static std::atomic<uint64_t> lastIdentifier;
    return ++lastIdentifier;
}

void HidConnection::deliverInput(uint64_t identifier, Vector<uint8_t>&& report, bool gone)
{
    RunLoop::mainSingleton().dispatch([identifier, report = WTF::move(report), gone]() mutable {
        auto found = liveConnectionsHaiku().find(identifier);
        if (found == liveConnectionsHaiku().end())
            return;
        RefPtr connection = found->value.get();
        if (!connection)
            return;
        if (gone) {
            // The key was pulled out. What it was asked stays unanswered;
            // the request goes on with the other authenticators, and the key
            // is a new one when it comes back (HidService).
            connection->m_gone = true;
            return;
        }
        // CTAPHID packets are whole 64-byte reports (kHidMaxPacketSize).
        if (report.size() != kHidMaxPacketSize)
            return;
        connection->receiveReport(WTF::move(report));
    });
}

Ref<HidConnection> HidConnection::create(std::shared_ptr<HIDHaiku::Connection>&& device, uint64_t identifier)
{
    return adoptRef(*new HidConnection(WTF::move(device), identifier));
}

HidConnection::HidConnection(IOHIDDeviceRef)
{
}

HidConnection::HidConnection(std::shared_ptr<HIDHaiku::Connection>&& device, uint64_t identifier)
    : m_device(WTF::move(device))
    , m_identifier(identifier)
{
    liveConnectionsHaiku().set(m_identifier, *this);
}

HidConnection::~HidConnection()
{
    if (m_identifier)
        liveConnectionsHaiku().remove(m_identifier);
    if (m_device)
        m_device->close();
}

void HidConnection::initialize()
{
    // The interface was opened by HidService, off the main thread (opening
    // raw USB blocks); its device thread already keeps a read pending.
    m_isInitialized = true;
}

void HidConnection::terminate()
{
    m_isInitialized = false;
    if (m_identifier)
        liveConnectionsHaiku().remove(m_identifier);
    // Reports already handed to the device thread (CTAPHID_CANCEL) go out
    // first: sendSync() waited for its own.
    if (m_device)
        m_device->close();
    auto pending = std::exchange(m_pendingSends, { });
    for (auto& callback : pending.values())
        callback(DataSent::No);
}

auto HidConnection::sendSync(const Vector<uint8_t>& data) -> DataSent
{
    ASSERT(m_isInitialized);
    if (!m_device || m_gone)
        return DataSent::No;
    struct Wait {
        std::binary_semaphore done { 0 };
        std::atomic<bool> ok { false };
    };
    auto wait = std::make_shared<Wait>();
    m_device->sendReport(kHidReportId, std::vector<uint8_t>(data.begin(), data.end()), [wait](HIDHaiku::Error error, std::vector<uint8_t>&&) {
        wait->ok = error == HIDHaiku::Error::None;
        wait->done.release();
    });
    if (!wait->done.try_acquire_for(syncSendDeadline))
        return DataSent::No;
    return wait->ok ? DataSent::Yes : DataSent::No;
}

void HidConnection::send(Vector<uint8_t>&& data, DataSentCallback&& callback)
{
    ASSERT(m_isInitialized);
    if (!m_device || m_gone) {
        RunLoop::mainSingleton().dispatch([callback = WTF::move(callback)]() mutable {
            callback(DataSent::No);
        });
        return;
    }
    // The callback stays here, on the main thread; the device thread's
    // completion names it by token.
    auto token = ++m_lastSend;
    m_pendingSends.set(token, WTF::move(callback));
    m_device->sendReport(kHidReportId, std::vector<uint8_t>(data.begin(), data.end()), [identifier = m_identifier, token](HIDHaiku::Error error, std::vector<uint8_t>&&) {
        bool ok = error == HIDHaiku::Error::None;
        RunLoop::mainSingleton().dispatch([identifier, token, ok] {
            auto found = liveConnectionsHaiku().find(identifier);
            if (found == liveConnectionsHaiku().end())
                return;
            if (RefPtr connection = found->value.get())
                connection->sent(token, ok);
        });
    });
}

void HidConnection::sent(uint64_t token, bool ok)
{
    auto callback = m_pendingSends.take(token);
    if (callback)
        callback(ok ? DataSent::Yes : DataSent::No);
}

void HidConnection::registerDataReceivedCallback(DataReceivedCallback&& callback)
{
    ASSERT(m_isInitialized);
    ASSERT(!m_inputCallback);
    m_inputCallback = WTF::move(callback);
    consumeReports();
    registerDataReceivedCallbackInternal();
}

void HidConnection::unregisterDataReceivedCallback()
{
    m_inputCallback = nullptr;
}

void HidConnection::receiveReport(Vector<uint8_t>&& report)
{
    m_inputReports.append(WTF::move(report));
    consumeReports();
}

void HidConnection::consumeReports()
{
    while (!m_inputReports.isEmpty() && m_inputCallback)
        m_inputCallback(m_inputReports.takeFirst());
}

void HidConnection::registerDataReceivedCallbackInternal()
{
}

} // namespace WebKit

#endif // ENABLE(WEB_AUTHN) && PLATFORM(HAIKU)
