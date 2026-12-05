/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WEBUSB)

#include "Document.h"
#include "ExceptionOr.h"
#include "USBDirection.h"
#include "USBEndpointType.h"
#include "USBTransferStatus.h"
#include <JavaScriptCore/DataView.h>
#include <wtf/JSONValues.h>
#include <wtf/RefCounted.h>

namespace WebCore {

class USBDevice;
class USBConfiguration;
class USBInterface;
class USBAlternateInterface;
class USBEndpoint;

class USBDeviceState final : public RefCounted<USBDeviceState> {
public:
    static Ref<USBDeviceState> create(Document& document, Ref<JSON::Object>&& value)
    { return adoptRef(*new USBDeviceState(document, WTF::move(value))); }
    Ref<JSON::Object> data;
    WeakPtr<Document, WeakPtrImplWithEventTargetData> document;
    bool opened { false };
    bool busy { false };
    bool forgotten { false };
private:
    USBDeviceState(Document& document, Ref<JSON::Object>&& value)
        : data(WTF::move(value)), document(document) { }
};

RefPtr<JSON::Object> usbFind(const JSON::Object&, ASCIILiteral array, ASCIILiteral key, unsigned value);
unsigned usbNumber(const JSON::Object&, ASCIILiteral key);

class USBConfiguration final : public RefCounted<USBConfiguration> {
public:
    static ExceptionOr<Ref<USBConfiguration>> create(USBDevice&, uint8_t);
    static Ref<USBConfiguration> create(USBDeviceState& state, Ref<JSON::Object>&& value)
    { return adoptRef(*new USBConfiguration(state, WTF::move(value))); }
    uint8_t configurationValue() const { return usbNumber(m_data, "configurationValue"_s); }
    String configurationName() const { return m_data->getString("configurationName"_s); }
    Vector<Ref<USBInterface>> interfaces() const;
    USBDeviceState& state() const { return m_state; }
    JSON::Object& data() const { return m_data; }
private:
    USBConfiguration(USBDeviceState& state, Ref<JSON::Object>&& data) : m_state(state), m_data(WTF::move(data)) { }
    Ref<USBDeviceState> m_state;
    Ref<JSON::Object> m_data;
};

class USBInterface final : public RefCounted<USBInterface> {
public:
    static ExceptionOr<Ref<USBInterface>> create(USBConfiguration&, uint8_t);
    static Ref<USBInterface> create(USBDeviceState& state, uint8_t configuration, Ref<JSON::Object>&& value)
    { return adoptRef(*new USBInterface(state, configuration, WTF::move(value))); }
    uint8_t interfaceNumber() const { return usbNumber(m_data, "interfaceNumber"_s); }
    bool claimed() const;
    Ref<USBAlternateInterface> alternate() const;
    Vector<Ref<USBAlternateInterface>> alternates() const;
    USBDeviceState& state() const { return m_state; }
    uint8_t configurationValue() const { return m_configuration; }
    JSON::Object& data() const { return m_data; }
private:
    USBInterface(USBDeviceState& state, uint8_t configuration, Ref<JSON::Object>&& data)
        : m_state(state), m_configuration(configuration), m_data(WTF::move(data)) { }
    RefPtr<JSON::Object> current() const;
    Ref<USBDeviceState> m_state;
    uint8_t m_configuration;
    Ref<JSON::Object> m_data;
};

class USBAlternateInterface final : public RefCounted<USBAlternateInterface> {
public:
    static ExceptionOr<Ref<USBAlternateInterface>> create(USBInterface&, uint8_t);
    static Ref<USBAlternateInterface> create(Ref<JSON::Object>&& value)
    { return adoptRef(*new USBAlternateInterface(WTF::move(value))); }
    uint8_t alternateSetting() const { return usbNumber(m_data, "alternateSetting"_s); }
    uint8_t interfaceClass() const { return usbNumber(m_data, "interfaceClass"_s); }
    uint8_t interfaceSubclass() const { return usbNumber(m_data, "interfaceSubclass"_s); }
    uint8_t interfaceProtocol() const { return usbNumber(m_data, "interfaceProtocol"_s); }
    String interfaceName() const { return m_data->getString("interfaceName"_s); }
    Vector<Ref<USBEndpoint>> endpoints() const;
    JSON::Object& data() const { return m_data; }
private:
    explicit USBAlternateInterface(Ref<JSON::Object>&& data) : m_data(WTF::move(data)) { }
    Ref<JSON::Object> m_data;
};

class USBEndpoint final : public RefCounted<USBEndpoint> {
public:
    static ExceptionOr<Ref<USBEndpoint>> create(USBAlternateInterface&, uint8_t, USBDirection);
    static Ref<USBEndpoint> create(Ref<JSON::Object>&& value)
    { return adoptRef(*new USBEndpoint(WTF::move(value))); }
    uint8_t endpointNumber() const { return usbNumber(m_data, "endpointNumber"_s); }
    USBDirection direction() const { return m_data->getBoolean("input"_s).value_or(false) ? USBDirection::In : USBDirection::Out; }
    USBEndpointType type() const
    {
        switch (usbNumber(m_data, "type"_s)) {
        case 1: return USBEndpointType::Isochronous;
        case 3: return USBEndpointType::Interrupt;
        default: return USBEndpointType::Bulk;
        }
    }
    uint32_t packetSize() const { return usbNumber(m_data, "packetSize"_s); }
private:
    explicit USBEndpoint(Ref<JSON::Object>&& data) : m_data(WTF::move(data)) { }
    Ref<JSON::Object> m_data;
};

class USBInTransferResult final : public RefCounted<USBInTransferResult> {
public:
    static Ref<USBInTransferResult> create(USBTransferStatus status, RefPtr<JSC::DataView>&& data = nullptr)
    { return adoptRef(*new USBInTransferResult(status, WTF::move(data))); }
    USBTransferStatus status() const { return m_status; }
    JSC::DataView* data() const { return m_data.get(); }
private:
    USBInTransferResult(USBTransferStatus status, RefPtr<JSC::DataView>&& data) : m_status(status), m_data(WTF::move(data)) { }
    USBTransferStatus m_status;
    RefPtr<JSC::DataView> m_data;
};

class USBIsochronousInTransferPacket final : public RefCounted<USBIsochronousInTransferPacket> {
public:
    static Ref<USBIsochronousInTransferPacket> create(USBTransferStatus status, RefPtr<JSC::DataView>&& data = nullptr)
    { return adoptRef(*new USBIsochronousInTransferPacket(status, WTF::move(data))); }
    USBTransferStatus status() const { return m_status; }
    JSC::DataView* data() const { return m_data.get(); }
private:
    USBIsochronousInTransferPacket(USBTransferStatus status, RefPtr<JSC::DataView>&& data) : m_status(status), m_data(WTF::move(data)) { }
    USBTransferStatus m_status;
    RefPtr<JSC::DataView> m_data;
};

class USBOutTransferResult final : public RefCounted<USBOutTransferResult> {
public:
    static Ref<USBOutTransferResult> create(USBTransferStatus status, uint32_t bytesWritten = 0)
    { return adoptRef(*new USBOutTransferResult(status, bytesWritten)); }
    USBTransferStatus status() const { return m_status; }
    uint32_t bytesWritten() const { return m_bytesWritten; }
private:
    USBOutTransferResult(USBTransferStatus status, uint32_t bytesWritten) : m_status(status), m_bytesWritten(bytesWritten) { }
    USBTransferStatus m_status;
    uint32_t m_bytesWritten;
};

class USBIsochronousOutTransferPacket final : public RefCounted<USBIsochronousOutTransferPacket> {
public:
    static Ref<USBIsochronousOutTransferPacket> create(USBTransferStatus status, uint32_t bytesWritten = 0)
    { return adoptRef(*new USBIsochronousOutTransferPacket(status, bytesWritten)); }
    USBTransferStatus status() const { return m_status; }
    uint32_t bytesWritten() const { return m_bytesWritten; }
private:
    USBIsochronousOutTransferPacket(USBTransferStatus status, uint32_t bytesWritten) : m_status(status), m_bytesWritten(bytesWritten) { }
    USBTransferStatus m_status;
    uint32_t m_bytesWritten;
};

class USBIsochronousInTransferResult final : public RefCounted<USBIsochronousInTransferResult> {
public:
    static Ref<USBIsochronousInTransferResult> create(Vector<Ref<USBIsochronousInTransferPacket>>&& packets, RefPtr<JSC::DataView>&& data = nullptr)
    { return adoptRef(*new USBIsochronousInTransferResult(WTF::move(packets), WTF::move(data))); }
    const Vector<Ref<USBIsochronousInTransferPacket>>& packets() const { return m_packets; }
    JSC::DataView* data() const { return m_data.get(); }
private:
    USBIsochronousInTransferResult(Vector<Ref<USBIsochronousInTransferPacket>>&& packets, RefPtr<JSC::DataView>&& data)
        : m_packets(WTF::move(packets)), m_data(WTF::move(data)) { }
    Vector<Ref<USBIsochronousInTransferPacket>> m_packets;
    RefPtr<JSC::DataView> m_data;
};
class USBIsochronousOutTransferResult final : public RefCounted<USBIsochronousOutTransferResult> {
public:
    static Ref<USBIsochronousOutTransferResult> create(Vector<Ref<USBIsochronousOutTransferPacket>>&& packets)
    { return adoptRef(*new USBIsochronousOutTransferResult(WTF::move(packets))); }
    const Vector<Ref<USBIsochronousOutTransferPacket>>& packets() const { return m_packets; }
private:
    explicit USBIsochronousOutTransferResult(Vector<Ref<USBIsochronousOutTransferPacket>>&& packets) : m_packets(WTF::move(packets)) { }
    Vector<Ref<USBIsochronousOutTransferPacket>> m_packets;
};
} // namespace WebCore
#endif
