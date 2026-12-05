/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

// Finds FIDO security keys on USB for a Web Authentication request. The
// Cocoa class of the same name is told about keys by IOHIDManager; here the
// USB device nodes are looked at once a second while a request waits (the
// WebHID device code, HIDHaiku::enumerateSecurityKeys, which reads a
// device's report descriptors once), so that a key plugged in after the
// prompt opened is found. Each new key is opened off the main thread and
// handed to upstream's FidoService (getInfo, then a CtapAuthenticator or
// U2fAuthenticator).

#pragma once

#if ENABLE(WEB_AUTHN)

// fido/ is not an include directory of this port.
#include "fido/FidoService.h"
#include "HidConnection.h"
#include <set>
#include <string>

namespace WebKit {

class HidService : public FidoService {
public:
    static Ref<HidService> create(AuthenticatorTransportServiceObserver&);
    ~HidService();

    // Upstream's mocks (MockHidService) add their one device here.
    void deviceAdded(IOHIDDeviceRef);

protected:
    explicit HidService(AuthenticatorTransportServiceObserver&);

private:
    void startDiscoveryInternal() final;

    // Overrided by MockHidService.
    virtual void platformStartDiscovery();
    virtual Ref<HidConnection> createHidConnection(IOHIDDeviceRef) const;

    void lookForKeys();

    // The keys handed on, by device node and identity: each is asked once,
    // until it is pulled out.
    std::set<std::string> m_keys;
    bool m_looking { false };
    // What the last look found, to log changes only.
    std::string m_lastCensus;
};

} // namespace WebKit

#endif // ENABLE(WEB_AUTHN)
