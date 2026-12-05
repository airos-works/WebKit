/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include "BluetoothTypesHaiku.h"
#include <chrono>
#include <deque>

namespace WebCore::BluetoothHaiku {
enum class ATTError { None, Timeout, Disconnected, Protocol, Remote, InvalidLength, Aborted };
struct ATTResult {
    ATTError error { ATTError::None };
    uint8_t remoteError { 0 };
    explicit operator bool() const { return error == ATTError::None; }
};
struct Notification { uint16_t handle; std::vector<uint8_t> value; };
class ATTTransport {
public:
    virtual ~ATTTransport() = default;
    virtual ATTResult send(std::span<const uint8_t>) = 0;
    virtual ATTResult receive(std::vector<uint8_t>&, unsigned timeoutMilliseconds) = 0;
    // air/OS confirms indications in the kernel, including when no user-space
    // receiver exists. Other transports must let this client confirm them.
    virtual bool confirmsIndications() const { return false; }
};
// One ATT transaction at a time, run on the owning connection's worker queue.
// Matches the native stack's default 23-byte MTU; long values use Read Blob
// and Prepare/Execute Write, with a 512-byte attribute limit.
class ATTClient {
public:
    explicit ATTClient(ATTTransport& transport) : m_transport(transport) { }
    ATTResult services(std::vector<Service>&, bool primary = true);
    ATTResult includedServices(const Service&, std::vector<Service>&);
    ATTResult characteristics(const Service&, std::vector<Characteristic>&);
    ATTResult descriptors(const Characteristic&, std::vector<Descriptor>&);
    ATTResult read(uint16_t handle, std::vector<uint8_t>&);
    ATTResult write(uint16_t handle, std::span<const uint8_t>, bool response = true);
    ATTResult pollNotifications(std::vector<Notification>&);
private:
    ATTResult exchange(std::span<const uint8_t>, uint8_t responseOpcode, std::vector<uint8_t>&);
    ATTResult unsolicited(std::span<const uint8_t>, bool& handled);
    ATTTransport& m_transport;
    std::deque<Notification> m_notifications;
};
}
