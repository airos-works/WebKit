/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "BluetoothATTClientHaiku.h"
#include <algorithm>

namespace WebCore::BluetoothHaiku {
static uint16_t read16(std::span<const uint8_t> data, size_t at = 0) { return data[at] | uint16_t(data[at + 1]) << 8; }
static void append16(std::vector<uint8_t>& data, uint16_t value) { data.push_back(value); data.push_back(value >> 8); }
static std::vector<uint8_t> rangeRequest(uint8_t opcode, uint16_t start, uint16_t end, uint16_t type)
{ std::vector<uint8_t> request { opcode }; append16(request, start); append16(request, end); append16(request, type); return request; }
static ATTResult badPacket() { return { ATTError::Protocol }; }

ATTResult ATTClient::unsolicited(std::span<const uint8_t> packet, bool& handled)
{
    handled = true;
    if (packet.empty() || packet.size() > 23) return badPacket();
    if (packet[0] == 0x1b || packet[0] == 0x1d) {
        if (packet.size() < 3 || !read16(packet, 1)) return badPacket();
        if (packet[0] == 0x1d && !m_transport.confirmsIndications()) {
            const std::array<uint8_t, 1> confirmation { 0x1e };
            if (auto result = m_transport.send(confirmation); !result) return result;
        }
        if (m_notifications.size() >= 256) m_notifications.pop_front();
        m_notifications.push_back({ read16(packet, 1), {packet.begin() + 3, packet.end()} });
        return {};
    }
    if (packet[0] == 0x02) {
        if (packet.size() != 3 || read16(packet, 1) < 23) return badPacket();
        const std::array<uint8_t, 3> response { 0x03, 23, 0 };
        return m_transport.send(response);
    }
    handled = false;
    return {};
}
ATTResult ATTClient::exchange(std::span<const uint8_t> request, uint8_t responseOpcode, std::vector<uint8_t>& response)
{
    if (request.empty() || request.size() > 23) return { ATTError::InvalidLength };
    if (auto result = m_transport.send(request); !result) return result;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        unsigned remaining = std::max<int64_t>(1, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count());
        if (auto result = m_transport.receive(response, remaining); !result) return result;
        bool handled = false;
        if (auto result = unsolicited(response, handled); !result) return result;
        if (handled) continue;
        if (response[0] == 0x01) {
            if (response.size() != 5 || response[1] != request[0] || !response[4]) return badPacket();
            return { ATTError::Remote, response[4] };
        }
        if (response[0] != responseOpcode) return badPacket();
        return {};
    }
    return { ATTError::Timeout };
}
ATTResult ATTClient::services(std::vector<Service>& output, bool primary)
{
    std::vector<Service> found;
    uint32_t start = 1;
    while (start <= 65535) {
        auto request = rangeRequest(0x10, start, 0xffff, primary ? 0x2800 : 0x2801);
        std::vector<uint8_t> response;
        auto result = exchange(request, 0x11, response);
        if (result.error == ATTError::Remote && result.remoteError == 0x0a) break;
        if (!result) return result;
        if (response.size() < 2 || (response[1] != 6 && response[1] != 20) || response.size() <= 2 || (response.size() - 2) % response[1]) return badPacket();
        size_t width = response[1];
        for (size_t at = 2; at < response.size(); at += width) {
            auto entry = std::span { response }.subspan(at, width);
            Service service { read16(entry), read16(entry, 2), *UUID::fromWire(entry.subspan(4)), primary };
            if (service.start < start || service.end < service.start || found.size() >= 256) return badPacket();
            found.push_back(service); start = uint32_t(service.end) + 1;
        }
    }
    output = std::move(found); return {};
}
ATTResult ATTClient::includedServices(const Service& parent, std::vector<Service>& output)
{
    if (!parent.start || parent.end < parent.start) return badPacket();
    std::vector<Service> found;
    uint32_t start = parent.start;
    while (start <= parent.end) {
        auto request = rangeRequest(0x08, start, parent.end, 0x2802);
        std::vector<uint8_t> response;
        auto result = exchange(request, 0x09, response);
        if (result.error == ATTError::Remote && result.remoteError == 0x0a) break;
        if (!result) return result;
        if (response.size() < 2 || (response[1] != 6 && response[1] != 8) || response.size() <= 2 || (response.size() - 2) % response[1]) return badPacket();
        size_t width = response[1];
        // A 128-bit included service omits its UUID from this declaration;
        // read the referenced service attribute to obtain it.
        for (size_t at = 2; at < response.size(); at += width) {
            auto entry = std::span { response }.subspan(at, width);
            uint16_t declaration = read16(entry);
            Service service { read16(entry, 2), read16(entry, 4), {}, false };
            if (declaration < start || declaration > parent.end || !service.start || service.end < service.start || found.size() >= 256) return badPacket();
            if (width == 8) service.uuid = *UUID::fromWire(entry.subspan(6));
            else {
                std::vector<uint8_t> value;
                if (auto readResult = read(service.start, value); !readResult) return readResult;
                auto uuid = UUID::fromWire(value);
                if (!uuid || value.size() != 16) return badPacket();
                service.uuid = *uuid;
            }
            found.push_back(service); start = uint32_t(declaration) + 1;
        }
    }
    output = std::move(found); return {};
}
ATTResult ATTClient::characteristics(const Service& service, std::vector<Characteristic>& output)
{
    if (!service.start || service.end < service.start) return badPacket();
    std::vector<Characteristic> found;
    uint32_t start = service.start;
    while (start <= service.end) {
        auto request = rangeRequest(0x08, start, service.end, 0x2803);
        std::vector<uint8_t> response;
        auto result = exchange(request, 0x09, response);
        if (result.error == ATTError::Remote && result.remoteError == 0x0a) break;
        if (!result) return result;
        if (response.size() < 2 || (response[1] != 7 && response[1] != 21) || response.size() <= 2 || (response.size() - 2) % response[1]) return badPacket();
        size_t width = response[1];
        for (size_t at = 2; at < response.size(); at += width) {
            auto entry = std::span { response }.subspan(at, width);
            Characteristic characteristic { read16(entry), read16(entry, 3), service.end, entry[2], *UUID::fromWire(entry.subspan(5)) };
            if (characteristic.declaration < start || characteristic.value <= characteristic.declaration || characteristic.value > service.end || found.size() >= 1024) return badPacket();
            if (!found.empty()) found.back().end = characteristic.declaration - 1;
            found.push_back(characteristic); start = uint32_t(characteristic.value) + 1;
        }
    }
    output = std::move(found); return {};
}
ATTResult ATTClient::descriptors(const Characteristic& characteristic, std::vector<Descriptor>& output)
{
    if (!characteristic.value || characteristic.end < characteristic.value) return badPacket();
    std::vector<Descriptor> found;
    uint32_t start = uint32_t(characteristic.value) + 1;
    while (start <= characteristic.end) {
        auto request = rangeRequest(0x04, start, characteristic.end, 0); request.resize(5);
        std::vector<uint8_t> response;
        auto result = exchange(request, 0x05, response);
        if (result.error == ATTError::Remote && result.remoteError == 0x0a) break;
        if (!result) return result;
        if (response.size() < 2 || (response[1] != 1 && response[1] != 2)) return badPacket();
        size_t width = response[1] == 1 ? 4 : 18;
        if (response.size() <= 2 || (response.size() - 2) % width) return badPacket();
        for (size_t at = 2; at < response.size(); at += width) {
            auto entry = std::span { response }.subspan(at, width);
            Descriptor descriptor { read16(entry), *UUID::fromWire(entry.subspan(2)) };
            if (descriptor.handle < start || descriptor.handle > characteristic.end || found.size() >= 256) return badPacket();
            found.push_back(descriptor); start = uint32_t(descriptor.handle) + 1;
        }
    }
    output = std::move(found); return {};
}
ATTResult ATTClient::read(uint16_t handle, std::vector<uint8_t>& output)
{
    if (!handle) return badPacket();
    std::vector<uint8_t> value;
    for (;;) {
        std::vector<uint8_t> request { uint8_t(value.empty() ? 0x0a : 0x0c) };
        append16(request, handle); if (!value.empty()) append16(request, value.size());
        std::vector<uint8_t> response;
        auto result = exchange(request, value.empty() ? 0x0b : 0x0d, response);
        if (!value.empty() && result.error == ATTError::Remote && (result.remoteError == 0x07 || result.remoteError == 0x0b)) break;
        if (!result) return result;
        if (response.size() - 1 > 512 - value.size()) return { ATTError::InvalidLength };
        value.insert(value.end(), response.begin() + 1, response.end());
        if (response.size() < 23) break;
    }
    output = std::move(value); return {};
}
ATTResult ATTClient::write(uint16_t handle, std::span<const uint8_t> value, bool response)
{
    if (!handle) return badPacket();
    if (value.size() > 512 || (!response && value.size() > 20)) return { ATTError::InvalidLength };
    if (value.size() <= 20) {
        std::vector<uint8_t> request { uint8_t(response ? 0x12 : 0x52) }; append16(request, handle);
        request.insert(request.end(), value.begin(), value.end());
        if (!response) return m_transport.send(request);
        std::vector<uint8_t> reply; auto result = exchange(request, 0x13, reply);
        return result && reply.size() != 1 ? badPacket() : result;
    }
    auto execute = [&](bool commit) {
        std::array<uint8_t, 2> request { 0x18, uint8_t(commit) };
        std::vector<uint8_t> reply; auto result = exchange(request, 0x19, reply);
        return result && reply.size() != 1 ? badPacket() : result;
    };
    for (size_t offset = 0; offset < value.size();) {
        size_t length = std::min<size_t>(18, value.size() - offset);
        std::vector<uint8_t> request { 0x16 }; append16(request, handle); append16(request, offset);
        request.insert(request.end(), value.begin() + offset, value.begin() + offset + length);
        std::vector<uint8_t> reply; auto result = exchange(request, 0x17, reply);
        if (!result || reply.size() != request.size() || !std::equal(reply.begin() + 1, reply.end(), request.begin() + 1)) {
            execute(false);
            return result ? badPacket() : result;
        }
        offset += length;
    }
    return execute(true);
}
ATTResult ATTClient::pollNotifications(std::vector<Notification>& output)
{
    // Bound each poll, even if the peripheral floods the link continuously.
    for (unsigned i = 0; i < 256; ++i) {
        std::vector<uint8_t> packet; auto result = m_transport.receive(packet, 0);
        if (result.error == ATTError::Timeout) break;
        if (!result) return result;
        bool handled = false; result = unsolicited(packet, handled);
        if (!result) return result;
        if (!handled) return badPacket();
    }
    output.assign(std::make_move_iterator(m_notifications.begin()), std::make_move_iterator(m_notifications.end()));
    m_notifications.clear(); return {};
}
}
