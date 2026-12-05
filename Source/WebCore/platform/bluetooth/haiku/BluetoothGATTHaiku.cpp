/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "BluetoothGATTHaiku.h"
#include <algorithm>

namespace WebCore::BluetoothHaiku {
GATTResult GATTConnection::checked(ATTResult result)
{
    if (result) return { };
    // A timeout/protocol error may leave a delayed response on the ATT channel.
    // Invalidate all capabilities; the broker must close the native connection.
    if (result.error != ATTError::Remote && result.error != ATTError::InvalidLength) invalidate();
    return { GATTError::ATT, result };
}
void GATTConnection::invalidate()
{
    m_valid = false;
    m_catalog.clear(); m_services.clear(); m_characteristics.clear(); m_descriptors.clear();
    m_discoveredCharacteristics.clear(); m_discoveredDescriptors.clear(); m_subscribed.clear();
    m_serviceChanged = 0;
}
void GATTConnection::addGrants(const std::set<UUID>& grants)
{
    for (auto& uuid : grants) if (!blocked(uuid)) m_grants.insert(uuid);
}
GATTResult GATTConnection::initialize()
{
    invalidate();
    std::vector<Service> primary, secondary;
    if (auto result = checked(m_client.services(primary)); !result) return result;
    auto secondaryResult = m_client.services(secondary, false);
    if (!secondaryResult && !(secondaryResult.error == ATTError::Remote && secondaryResult.remoteError == 0x10)) return checked(secondaryResult);
    m_catalog = std::move(primary);
    m_catalog.insert(m_catalog.end(), secondary.begin(), secondary.end());
    std::sort(m_catalog.begin(), m_catalog.end(), [](auto& a, auto& b) { return a.start < b.start; });
    for (size_t i = 1; i < m_catalog.size(); ++i)
        if (m_catalog[i].start <= m_catalog[i - 1].end) return checked({ ATTError::Protocol });
    // Subscribe internally to Service Changed, when supported. A changed
    // database invalidates all cached handles, including queued web operations.
    // The broker disconnects rather than reusing an old handle for new data.
    for (auto& service : m_catalog) {
        if (service.uuid != UUID::alias(0x1801)) continue;
        std::vector<Characteristic> characteristics;
        auto status = m_client.characteristics(service, characteristics);
        if (!status) {
            if (status.error == ATTError::Remote) continue;
            return checked(status);
        }
        for (auto& characteristic : characteristics) {
            if (characteristic.uuid != UUID::alias(0x2a05) || !(characteristic.properties & 0x20)) continue;
            std::vector<Descriptor> descriptors;
            status = m_client.descriptors(characteristic, descriptors);
            if (!status) {
                if (status.error == ATTError::Remote) continue;
                return checked(status);
            }
            auto cccd = std::find_if(descriptors.begin(), descriptors.end(), [](auto& descriptor) { return descriptor.uuid == UUID::alias(0x2902); });
            if (cccd == descriptors.end()) continue;
            const std::array<uint8_t, 2> indicate { 2, 0 };
            status = m_client.write(cccd->handle, indicate);
            if (status) m_serviceChanged = characteristic.value;
            else if (status.error != ATTError::Remote) return checked(status);
        }
    }
    m_valid = true;
    return { };
}
GATTResult GATTConnection::checkServiceQuery(const std::optional<UUID>& query) const
{
    if (!m_valid) return { GATTError::InvalidState, { } };
    if (query && !allowed(*query)) return { GATTError::Security, { } };
    return { };
}
GATTResult GATTConnection::services(std::optional<UUID> query, std::vector<Service>& output)
{
    output.clear();
    if (auto result = checkServiceQuery(query); !result) return result;
    for (auto& service : m_catalog) {
        if (service.primary && allowed(service.uuid) && (!query || service.uuid == *query)) {
            m_services[service.start] = service;
            output.push_back(service);
        }
    }
    return { };
}
GATTResult GATTConnection::includedServices(uint16_t parent, std::optional<UUID> query, std::vector<Service>& output)
{
    output.clear();
    if (auto result = checkServiceQuery(query); !result) return result;
    auto service = m_services.find(parent);
    if (service == m_services.end()) return { GATTError::Security, { } };
    std::vector<Service> found;
    if (auto result = checked(m_client.includedServices(service->second, found)); !result) return result;
    for (auto& included : found) {
        auto catalog = std::find_if(m_catalog.begin(), m_catalog.end(), [&](auto& known) { return known.start == included.start && known.end == included.end && known.uuid == included.uuid; });
        if (catalog == m_catalog.end()) return checked({ ATTError::Protocol });
        if (allowed(catalog->uuid) && (!query || catalog->uuid == *query)) {
            m_services[catalog->start] = *catalog;
            output.push_back(*catalog);
        }
    }
    return { };
}
GATTResult GATTConnection::characteristics(uint16_t parent, std::optional<UUID> query, std::vector<GATTCharacteristic>& output)
{
    output.clear();
    if (!m_valid) return { GATTError::InvalidState, { } };
    if (query && blocked(*query)) return { GATTError::Security, { } };
    auto service = m_services.find(parent);
    if (service == m_services.end()) return { GATTError::Security, { } };
    if (!m_discoveredCharacteristics.contains(parent)) {
        std::vector<Characteristic> found;
        if (auto result = checked(m_client.characteristics(service->second, found)); !result) return result;
        if (m_characteristics.size() + found.size() > 4096) return checked({ ATTError::Protocol });
        for (auto& characteristic : found) {
            if (blocked(characteristic.uuid)) continue;
            m_characteristics[characteristic.value] = { characteristic, parent, 0 };
        }
        m_discoveredCharacteristics.insert(parent);
        // Extended properties live in a descriptor rather than the declaration.
        for (auto& characteristic : found) {
            if (blocked(characteristic.uuid) || !(characteristic.properties & 0x80)) continue;
            if (auto result = rememberDescriptors(characteristic.value); !result) return result;
            for (auto& [handle, descriptor] : m_descriptors) {
                if (descriptor.characteristic != characteristic.value || descriptor.attribute.uuid != UUID::alias(0x2900)) continue;
                std::vector<uint8_t> value;
                if (auto result = checked(m_client.read(handle, value)); !result) return result;
                if (value.size() != 2) return checked({ ATTError::Protocol });
                m_characteristics[characteristic.value].extendedProperties = value[0] | uint16_t(value[1]) << 8;
            }
        }
    }
    for (auto& [_, characteristic] : m_characteristics)
        if (characteristic.service == parent && (!query || characteristic.attribute.uuid == *query)) output.push_back(characteristic);
    return { };
}
GATTResult GATTConnection::rememberDescriptors(uint16_t parent)
{
    auto characteristic = m_characteristics.find(parent);
    if (characteristic == m_characteristics.end()) return { GATTError::Security, { } };
    if (m_discoveredDescriptors.contains(parent)) return { };
    std::vector<Descriptor> found;
    if (auto result = checked(m_client.descriptors(characteristic->second.attribute, found)); !result) return result;
    if (m_descriptors.size() + found.size() > 4096) return checked({ ATTError::Protocol });
    for (auto& descriptor : found) if (!blocked(descriptor.uuid)) m_descriptors[descriptor.handle] = { descriptor, parent };
    m_discoveredDescriptors.insert(parent);
    return { };
}
GATTResult GATTConnection::descriptors(uint16_t parent, std::optional<UUID> query, std::vector<GATTDescriptor>& output)
{
    output.clear();
    if (!m_valid) return { GATTError::InvalidState, { } };
    if (query && blocked(*query)) return { GATTError::Security, { } };
    if (auto result = rememberDescriptors(parent); !result) return result;
    for (auto& [_, descriptor] : m_descriptors)
        if (descriptor.characteristic == parent && (!query || descriptor.attribute.uuid == *query)) output.push_back(descriptor);
    return { };
}
GATTResult GATTConnection::read(uint16_t handle, bool descriptor, std::vector<uint8_t>& output)
{
    output.clear();
    if (!m_valid) return { GATTError::InvalidState, { } };
    if (descriptor) {
        auto item = m_descriptors.find(handle);
        if (item == m_descriptors.end() || blocked(item->second.attribute.uuid, Access::Read)) return { GATTError::Security, { } };
    } else {
        auto item = m_characteristics.find(handle);
        if (item == m_characteristics.end() || blocked(item->second.attribute.uuid, Access::Read)) return { GATTError::Security, { } };
        if (!(item->second.attribute.properties & 2)) return { GATTError::NotSupported, { } };
    }
    return checked(m_client.read(handle, output));
}
GATTResult GATTConnection::write(uint16_t handle, bool descriptor, std::span<const uint8_t> value, bool response)
{
    if (!m_valid) return { GATTError::InvalidState, { } };
    if (descriptor) {
        auto item = m_descriptors.find(handle);
        if (item == m_descriptors.end() || blocked(item->second.attribute.uuid, Access::Write)) return { GATTError::Security, { } };
        if (!response) return { GATTError::NotSupported, { } };
    } else {
        auto item = m_characteristics.find(handle);
        if (item == m_characteristics.end() || blocked(item->second.attribute.uuid, Access::Write)) return { GATTError::Security, { } };
        if (!(item->second.attribute.properties & (response ? 8 : 4))) return { GATTError::NotSupported, { } };
    }
    return checked(m_client.write(handle, value, response));
}
GATTResult GATTConnection::notifications(uint16_t handle, bool enable)
{
    if (!m_valid) return { GATTError::InvalidState, { } };
    auto item = m_characteristics.find(handle);
    if (item == m_characteristics.end() || blocked(item->second.attribute.uuid, Access::Read)) return { GATTError::Security, { } };
    if (handle == m_serviceChanged) return { GATTError::NotSupported, { } };
    auto properties = item->second.attribute.properties;
    if (!(properties & 0x30)) return { GATTError::NotSupported, { } };
    if (m_subscribed.contains(handle) == enable) return { };
    if (auto result = rememberDescriptors(handle); !result) return result;
    auto cccd = std::find_if(m_descriptors.begin(), m_descriptors.end(), [&](auto& entry) { return entry.second.characteristic == handle && entry.second.attribute.uuid == UUID::alias(0x2902); });
    if (cccd == m_descriptors.end()) return { GATTError::NotSupported, { } };
    const std::array<uint8_t, 2> value { uint8_t(enable ? (properties & 0x10 ? 1 : 2) : 0), 0 };
    if (auto result = checked(m_client.write(cccd->first, value)); !result) return result;
    if (enable) m_subscribed.insert(handle);
    else m_subscribed.erase(handle);
    return { };
}
GATTResult GATTConnection::poll(std::vector<Notification>& output)
{
    output.clear();
    if (!m_valid) return { GATTError::InvalidState, { } };
    std::vector<Notification> found;
    if (auto result = checked(m_client.pollNotifications(found)); !result) return result;
    for (auto& notification : found) {
        if (notification.handle == m_serviceChanged) {
            invalidate();
            output.clear();
            return { GATTError::InvalidState, { } };
        }
        if (m_subscribed.contains(notification.handle)) output.push_back(std::move(notification));
    }
    return { };
}
}
