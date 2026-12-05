/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WEB_BLUETOOTH)
#include "BluetoothDevice.h"
#include "BluetoothUUID.h"
#include "BufferSource.h"
#include "JSValueInWrappedObject.h"
#include <JavaScriptCore/DataView.h>
namespace WebCore {
class BluetoothRemoteGATTDescriptor;
class BluetoothRemoteGATTServer final : public RefCounted<BluetoothRemoteGATTServer>, public CanMakeWeakPtr<BluetoothRemoteGATTServer> {
public:
    static Ref<BluetoothRemoteGATTServer> create(BluetoothDevice& device) { return adoptRef(*new BluetoothRemoteGATTServer(device)); }
    BluetoothDevice& device() const { return m_device; }
    bool connected() const { return m_device->connected(); }
    void connect(DOMPromiseDeferred<IDLInterface<BluetoothRemoteGATTServer>>&&);
    void disconnect() { m_device->disconnect(); }
    void getPrimaryService(BluetoothUUIDValue&&, DOMPromiseDeferred<IDLInterface<BluetoothRemoteGATTService>>&&);
    void getPrimaryServices(std::optional<BluetoothUUIDValue>&&, DOMPromiseDeferred<IDLSequence<IDLInterface<BluetoothRemoteGATTService>>>&&);
private:
    explicit BluetoothRemoteGATTServer(BluetoothDevice& device) : m_device(device) { }
    Ref<BluetoothDevice> m_device;
};
class BluetoothRemoteGATTService final : public RefCounted<BluetoothRemoteGATTService>, public EventTarget {
    WTF_MAKE_TZONE_ALLOCATED(BluetoothRemoteGATTService);
public:
    static Ref<BluetoothRemoteGATTService> create(BluetoothDevice& device, Ref<JSON::Object>&& data)
    { return adoptRef(*new BluetoothRemoteGATTService(device, WTF::move(data))); }
    void ref() const { RefCounted::ref(); }
    void deref() const { RefCounted::deref(); }
    USING_CAN_MAKE_WEAKPTR(EventTarget);
    ScriptExecutionContext* scriptExecutionContext() const final { return m_device->scriptExecutionContext(); }
    BluetoothDevice& device() const { return m_device; }
    String uuid() const { return m_uuid; }
    bool isPrimary() const { return m_primary; }
    unsigned handle() const { return m_handle; }
    String generation() const { return m_generation; }
    void getCharacteristic(BluetoothUUIDValue&&, DOMPromiseDeferred<IDLInterface<BluetoothRemoteGATTCharacteristic>>&&);
    void getCharacteristics(std::optional<BluetoothUUIDValue>&&, DOMPromiseDeferred<IDLSequence<IDLInterface<BluetoothRemoteGATTCharacteristic>>>&&);
    void getIncludedService(BluetoothUUIDValue&&, DOMPromiseDeferred<IDLInterface<BluetoothRemoteGATTService>>&&);
    void getIncludedServices(std::optional<BluetoothUUIDValue>&&, DOMPromiseDeferred<IDLSequence<IDLInterface<BluetoothRemoteGATTService>>>&&);
    void dispatchEvent(Event&) final;
private:
    BluetoothRemoteGATTService(BluetoothDevice&, Ref<JSON::Object>&&);
    EventTargetInterfaceType eventTargetInterface() const final { return EventTargetInterfaceType::BluetoothRemoteGATTService; }
    void refEventTarget() final { ref(); }
    void derefEventTarget() final { deref(); }
    Ref<BluetoothDevice> m_device;
    String m_uuid, m_generation;
    unsigned m_handle;
    bool m_primary;
};
class BluetoothCharacteristicProperties final : public RefCounted<BluetoothCharacteristicProperties> {
public:
    static Ref<BluetoothCharacteristicProperties> create(uint8_t bits, uint16_t extended)
    { return adoptRef(*new BluetoothCharacteristicProperties(bits, extended)); }
    bool broadcast() const { return m_bits & 1; }
    bool read() const { return m_bits & 2; }
    bool writeWithoutResponse() const { return m_bits & 4; }
    bool write() const { return m_bits & 8; }
    bool notify() const { return m_bits & 16; }
    bool indicate() const { return m_bits & 32; }
    bool authenticatedSignedWrites() const { return m_bits & 64; }
    bool reliableWrite() const { return m_extended & 1; }
    bool writableAuxiliaries() const { return m_extended & 2; }
private:
    BluetoothCharacteristicProperties(uint8_t bits, uint16_t extended) : m_bits(bits), m_extended(extended) { }
    uint8_t m_bits;
    uint16_t m_extended;
};
class BluetoothRemoteGATTCharacteristic final : public RefCounted<BluetoothRemoteGATTCharacteristic>, public EventTarget, public ActiveDOMObject {
    WTF_MAKE_TZONE_ALLOCATED(BluetoothRemoteGATTCharacteristic);
public:
    static Ref<BluetoothRemoteGATTCharacteristic> create(BluetoothRemoteGATTService&, Ref<JSON::Object>&&);
    ~BluetoothRemoteGATTCharacteristic();
    void ref() const final { RefCounted::ref(); }
    void deref() const final { RefCounted::deref(); }
    USING_CAN_MAKE_WEAKPTR(EventTarget);
    ScriptExecutionContext* scriptExecutionContext() const final { return ActiveDOMObject::scriptExecutionContext(); }
    BluetoothRemoteGATTService& service() const { return m_service; }
    String uuid() const { return m_uuid; }
    unsigned handle() const { return m_handle; }
    BluetoothCharacteristicProperties& properties() const { return m_properties; }
    JSC::DataView* value() const { return m_value.get(); }
    JSValueInWrappedObject& cachedValue() { return m_cachedValue; }
    void getDescriptor(BluetoothUUIDValue&&, DOMPromiseDeferred<IDLInterface<BluetoothRemoteGATTDescriptor>>&&);
    void getDescriptors(std::optional<BluetoothUUIDValue>&&, DOMPromiseDeferred<IDLSequence<IDLInterface<BluetoothRemoteGATTDescriptor>>>&&);
    void readValue(Ref<DeferredPromise>&&);
    void writeValue(BufferSource&&, DOMPromiseDeferred<void>&&);
    void writeValueWithResponse(BufferSource&&, DOMPromiseDeferred<void>&&);
    void writeValueWithoutResponse(BufferSource&&, DOMPromiseDeferred<void>&&);
    void startNotifications(DOMPromiseDeferred<IDLInterface<BluetoothRemoteGATTCharacteristic>>&&);
    void stopNotifications(DOMPromiseDeferred<IDLInterface<BluetoothRemoteGATTCharacteristic>>&&);
    void notification(Vector<uint8_t>&&);
    void disconnected() { m_notifying = false; }
    void dispatchEvent(Event&) final;
private:
    BluetoothRemoteGATTCharacteristic(BluetoothRemoteGATTService&, Ref<JSON::Object>&&);
    EventTargetInterfaceType eventTargetInterface() const final { return EventTargetInterfaceType::BluetoothRemoteGATTCharacteristic; }
    void refEventTarget() final { ref(); }
    void derefEventTarget() final { deref(); }
    void stop() final { m_notifying = false; }
    bool virtualHasPendingActivity() const final { return m_notifying && m_service->device().connected(); }
    void write(BufferSource&&, bool response, DOMPromiseDeferred<void>&&);
    void setNotifications(bool, DOMPromiseDeferred<IDLInterface<BluetoothRemoteGATTCharacteristic>>&&);
    Ref<JSON::Object> arguments(ASCIILiteral) const;
    void setValue(Vector<uint8_t>&&);
    Ref<BluetoothRemoteGATTService> m_service;
    Ref<BluetoothCharacteristicProperties> m_properties;
    String m_uuid;
    unsigned m_handle;
    RefPtr<JSC::DataView> m_value;
    JSValueInWrappedObject m_cachedValue;
    HashMap<unsigned, WeakPtr<BluetoothRemoteGATTDescriptor>> m_descriptors;
    bool m_notifying { false };
};
class BluetoothRemoteGATTDescriptor final : public RefCounted<BluetoothRemoteGATTDescriptor>, public CanMakeWeakPtr<BluetoothRemoteGATTDescriptor>, public ScriptWrappable {
    WTF_MAKE_TZONE_ALLOCATED(BluetoothRemoteGATTDescriptor);
public:
    static Ref<BluetoothRemoteGATTDescriptor> create(BluetoothRemoteGATTCharacteristic& characteristic, Ref<JSON::Object>&& data)
    { return adoptRef(*new BluetoothRemoteGATTDescriptor(characteristic, WTF::move(data))); }
    BluetoothRemoteGATTCharacteristic& characteristic() const { return m_characteristic; }
    String uuid() const { return m_uuid; }
    JSC::DataView* value() const { return m_value.get(); }
    JSValueInWrappedObject& cachedValue() { return m_cachedValue; }
    void readValue(Ref<DeferredPromise>&&);
    void writeValue(BufferSource&&, DOMPromiseDeferred<void>&&);
private:
    void setValue(Vector<uint8_t>&&);
    BluetoothRemoteGATTDescriptor(BluetoothRemoteGATTCharacteristic&, Ref<JSON::Object>&&);
    Ref<JSON::Object> arguments(ASCIILiteral) const;
    Ref<BluetoothRemoteGATTCharacteristic> m_characteristic;
    String m_uuid;
    unsigned m_handle;
    RefPtr<JSC::DataView> m_value;
    JSValueInWrappedObject m_cachedValue;
};
}
SPECIALIZE_TYPE_TRAITS_EVENTTARGET(BluetoothRemoteGATTService)
SPECIALIZE_TYPE_TRAITS_EVENTTARGET(BluetoothRemoteGATTCharacteristic)
#endif
