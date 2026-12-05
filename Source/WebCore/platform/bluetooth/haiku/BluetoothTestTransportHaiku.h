/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include "BluetoothATTClientHaiku.h"
#include <algorithm>
#include <map>
namespace WebCore::BluetoothHaiku {
// Deterministic ATT peer for native end-to-end tests. Selected only by the
// host's explicit test environment, never by a document or a physical address.
class TestTransport final : public ATTTransport {
public:
    TestTransport()
        : m_attributes {
            { 1, { 0x2800, { 0x0f, 0x18 } } },
            { 2, { 0x2803, { 0x1e, 3, 0, 0x19, 0x2a } } },
            { 3, { 0x2a19, { 88 } } },
            { 4, { 0x2902, { 0, 0 } } },
            { 5, { 0x2901, { 'B', 'a', 't', 't', 'e', 'r', 'y' } } },
            { 6, { 0x2803, { 2, 7, 0, 0x25, 0x2a } } },
            { 7, { 0x2a25, { 'p', 'r', 'i', 'v', 'a', 't', 'e' } } },
            { 8, { 0x2802, { 11, 0, 20, 0, 0x0a, 0x18 } } },
            { 11, { 0x2800, { 0x0a, 0x18 } } },
            { 12, { 0x2803, { 2, 13, 0, 0x29, 0x2a } } },
            { 13, { 0x2a29, { 'S', 'u', 'm', 'm', 'i', 't' } } },
            { 21, { 0x2800, { 0x12, 0x18 } } },
            { 31, { 0x2800, { 1, 0x18 } } },
            { 32, { 0x2803, { 0x20, 33, 0, 5, 0x2a } } },
            { 33, { 0x2a05, { 1, 0, 0xff, 0xff } } },
            { 34, { 0x2902, { 0, 0 } } }
        } { }
    ATTResult send(std::span<const uint8_t> packet) final
    {
        if (packet.empty() || packet.size() > 23) return { ATTError::Protocol };
        auto word = [&](size_t i) -> uint16_t { return i + 1 < packet.size() ? uint16_t(packet[i]) | uint16_t(packet[i + 1]) << 8 : 0; };
        auto handle = word(1);
        auto error = [&](uint8_t value) { m_replies.push_back({ 1, packet[0], uint8_t(handle), uint8_t(handle >> 8), value }); };
        auto appendWord = [](auto& bytes, uint16_t value) { bytes.push_back(uint8_t(value)); bytes.push_back(uint8_t(value >> 8)); };
        auto attribute = m_attributes.find(handle);
        switch (packet[0]) {
        case 0x10: case 0x08: case 0x04: {
            if (packet.size() != (packet[0] == 0x04 ? 5u : 7u)) return { ATTError::Protocol };
            uint16_t end = word(3), type = word(5);
            if (packet[0] == 0x10 && type != 0x2800) { error(0x10); break; }
            std::vector<uint8_t> reply { uint8_t(packet[0] + 1), uint8_t(packet[0] == 0x04 ? 1 : 0) };
            size_t itemSize = 0;
            for (auto it = m_attributes.lower_bound(handle); it != m_attributes.end() && it->first <= end; ++it) {
                if (packet[0] != 0x04 && it->second.type != type) continue;
                std::vector<uint8_t> item; appendWord(item, it->first);
                if (packet[0] == 0x04) appendWord(item, it->second.type);
                else {
                    if (packet[0] == 0x10) appendWord(item, it->first == 1 ? 10 : it->first == 11 ? 20 : it->first == 21 ? 30 : 40);
                    item.insert(item.end(), it->second.value.begin(), it->second.value.end());
                }
                if (reply.size() + item.size() > 23 || (itemSize && itemSize != item.size())) break;
                itemSize = item.size(); reply.insert(reply.end(), item.begin(), item.end());
            }
            if (reply.size() == 2) error(0x0a);
            else { if (packet[0] != 0x04) reply[1] = uint8_t(itemSize); m_replies.push_back(std::move(reply)); }
            break;
        }
        case 0x0a: case 0x0c: {
            if (attribute == m_attributes.end()) { error(1); break; }
            auto& value = attribute->second.value; size_t offset = packet[0] == 0x0c ? word(3) : 0;
            if (offset > value.size()) { error(7); break; }
            std::vector<uint8_t> reply { uint8_t(packet[0] + 1) };
            reply.insert(reply.end(), value.begin() + offset, value.begin() + std::min(offset + 22, value.size()));
            m_replies.push_back(std::move(reply)); break;
        }
        case 0x12: case 0x52:
            if (attribute == m_attributes.end()) { if (packet[0] == 0x12) error(1); break; }
            attribute->second.value.assign(packet.begin() + 3, packet.end());
            if (packet[0] == 0x12) m_replies.push_back({ 0x13 });
            changed(handle); break;
        case 0x16: {
            if (attribute == m_attributes.end()) { error(1); break; }
            if ((m_preparedHandle && m_preparedHandle != handle) || word(3) != m_prepared.size()) { error(7); break; }
            m_preparedHandle = handle; m_prepared.insert(m_prepared.end(), packet.begin() + 5, packet.end());
            std::vector<uint8_t> echo(packet.begin(), packet.end()); echo[0] = 0x17; m_replies.push_back(std::move(echo)); break;
        }
        case 0x18:
            m_replies.push_back({ 0x19 });
            if (packet.size() == 2 && packet[1] && m_preparedHandle) { m_attributes[m_preparedHandle].value = m_prepared; changed(m_preparedHandle); }
            m_preparedHandle = 0; m_prepared.clear(); break;
        case 0x1e: break;
        default: error(6); break;
        }
        return { };
    }
    ATTResult receive(std::vector<uint8_t>& packet, unsigned) final
    {
        if (m_replies.empty()) return { ATTError::Timeout };
        packet = std::move(m_replies.front()); m_replies.pop_front(); return { };
    }
private:
    void changed(uint16_t handle)
    {
        auto& value = m_attributes[3].value;
        if (handle == 3 && value == std::vector<uint8_t> { 254 } && m_attributes[34].value == std::vector<uint8_t> { 2, 0 })
            m_replies.push_back({ 0x1d, 33, 0, 1, 0, 0xff, 0xff });
        else if ((handle == 3 || handle == 4) && m_attributes[4].value == std::vector<uint8_t> { 1, 0 }) {
            std::vector<uint8_t> notification { 0x1b, 3, 0 };
            notification.insert(notification.end(), value.begin(), value.begin() + std::min<size_t>(20, value.size()));
            m_replies.push_back(std::move(notification));
        }
    }
    struct Attribute { uint16_t type; std::vector<uint8_t> value; };
    std::map<uint16_t, Attribute> m_attributes;
    std::deque<std::vector<uint8_t>> m_replies;
    uint16_t m_preparedHandle { 0 };
    std::vector<uint8_t> m_prepared;
};
}
