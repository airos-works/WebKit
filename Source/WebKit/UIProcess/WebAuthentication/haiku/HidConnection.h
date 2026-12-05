/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

// A FIDO security key's HID interface, under upstream's portable CTAPHID
// driver (fido/CtapHidDriver). The Cocoa class of the same name sits on
// IOHIDDevice; this one on the WebHID device code (HIDHaiku::Connection,
// raw USB), which owns the interface on a device thread of its own. Its
// output reports and their completions, and its input reports, come back to
// the main run loop, where upstream's driver expects them.

#pragma once

#if ENABLE(WEB_AUTHN)

#include <wtf/CompletionHandler.h>
#include <wtf/Deque.h>
#include <wtf/Forward.h>
#include <wtf/Function.h>
#include <wtf/HashMap.h>
#include <wtf/Noncopyable.h>
#include <wtf/RefCountedAndCanMakeWeakPtr.h>
#include <wtf/Vector.h>
#include <memory>

namespace WebKit {

namespace HIDHaiku {
class Connection;
}

// Upstream's HID classes name a device by IOKit's handle. Here a real key
// comes with its open interface (HidConnection::create below), and
// upstream's mocks (MockHidService, MockHidConnection) pass none.
struct HidDeviceHaiku;
using IOHIDDeviceRef = HidDeviceHaiku*;

class HidConnection : public RefCountedAndCanMakeWeakPtr<HidConnection> {
    WTF_MAKE_NONCOPYABLE(HidConnection);
public:
    enum class DataSent : bool { No, Yes };

    using DataSentCallback = CompletionHandler<void(DataSent)>;
    using DataReceivedCallback = Function<void(Vector<uint8_t>&&)>;

    // A key opened by HidService. identifier is the one its input handler
    // was given (deliverInput()).
    static Ref<HidConnection> create(std::shared_ptr<HIDHaiku::Connection>&&, uint64_t identifier);
    virtual ~HidConnection();

    // Overrided by MockHidConnection.
    virtual void initialize();
    virtual void terminate();
    virtual DataSent sendSync(const Vector<uint8_t>& data);
    // Caller should send data again after callback is invoked to control flow.
    virtual void send(Vector<uint8_t>&& data, DataSentCallback&&);
    void registerDataReceivedCallback(DataReceivedCallback&&);
    void unregisterDataReceivedCallback();
    void invalidateCache() { m_inputReports.clear(); }

    void receiveReport(Vector<uint8_t>&&);

    // Any thread: an input report of the key whose input handler was given
    // identifier, or (gone) its removal. The connection gets it on the main
    // run loop, if it is still there.
    static void deliverInput(uint64_t identifier, Vector<uint8_t>&& report, bool gone);
    // A new identifier for a key's input handler. Any thread.
    static uint64_t nextIdentifier();

protected:
    explicit HidConnection(IOHIDDeviceRef);
    bool isInitialized() const { return m_isInitialized; }
    void setIsInitialized(bool isInitialized) { m_isInitialized = isInitialized; }

private:
    HidConnection(std::shared_ptr<HIDHaiku::Connection>&&, uint64_t identifier);
    void consumeReports();
    void sent(uint64_t token, bool ok);

    // Overrided by MockHidConnection.
    virtual void registerDataReceivedCallbackInternal();

    std::shared_ptr<HIDHaiku::Connection> m_device;
    uint64_t m_identifier { 0 };
    bool m_gone { false };
    // Could queue data requested by other applications.
    Deque<Vector<uint8_t>> m_inputReports;
    DataReceivedCallback m_inputCallback;
    // send()'s callbacks while the device thread writes, by token.
    HashMap<uint64_t, DataSentCallback> m_pendingSends;
    uint64_t m_lastSend { 0 };
    bool m_isInitialized { false };
};

} // namespace WebKit

#endif // ENABLE(WEB_AUTHN)
