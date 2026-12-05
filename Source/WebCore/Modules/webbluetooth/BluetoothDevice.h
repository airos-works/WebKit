/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WEB_BLUETOOTH)
#include "Bluetooth.h"
#include <wtf/WeakPtr.h>
namespace WebCore {
class BluetoothRemoteGATTServer;
class BluetoothRemoteGATTService;
class BluetoothRemoteGATTCharacteristic;
class BluetoothDevice final : public RefCounted<BluetoothDevice>, public EventTarget, public ActiveDOMObject {
    WTF_MAKE_TZONE_ALLOCATED(BluetoothDevice);
public:
    static Ref<BluetoothDevice> create(Document&, Bluetooth&, Ref<JSON::Object>&&);
    ~BluetoothDevice();
    void ref() const final { RefCounted::ref(); }
    void deref() const final { RefCounted::deref(); }
    USING_CAN_MAKE_WEAKPTR(EventTarget);
    ScriptExecutionContext* scriptExecutionContext() const final { return ActiveDOMObject::scriptExecutionContext(); }
    String id() const { return m_id; }
    String name() const { return m_name; }
    Ref<BluetoothRemoteGATTServer> gatt();
    void forget(DOMPromiseDeferred<void>&&);
    bool forgotten() const { return m_forgotten; }
    bool connected() const { return m_connected; }
    String generation() const { return m_generation; }
    Document* document() const;
    Bluetooth* bluetooth() const { return m_bluetooth.get(); }
    void connect(DOMPromiseDeferred<IDLInterface<BluetoothRemoteGATTServer>>&&);
    void disconnect();
    void disconnected(bool dispatch = true);
    Ref<JSON::Object> arguments(ASCIILiteral) const;
    void perform(const String& generation, Ref<JSON::Object>&&, Vector<uint8_t>&&, Bluetooth::Completion&&);
    Ref<BluetoothRemoteGATTService> service(Ref<JSON::Object>&&);
    Ref<BluetoothRemoteGATTCharacteristic> characteristic(BluetoothRemoteGATTService&, Ref<JSON::Object>&&);
    void dispatchEvent(Event&) final;
private:
    BluetoothDevice(Document&, Bluetooth&, Ref<JSON::Object>&&);
    EventTargetInterfaceType eventTargetInterface() const final { return EventTargetInterfaceType::BluetoothDevice; }
    void refEventTarget() final { ref(); }
    void derefEventTarget() final { deref(); }
    void stop() final;
    void suspend(ReasonForSuspension) final;
    void resume() final;
    bool virtualHasPendingActivity() const final;
    void poll();
    void deliverNotifications(const JSON::Object&);
    String m_id, m_name, m_generation;
    WeakPtr<Bluetooth, WeakPtrImplWithEventTargetData> m_bluetooth;
    WeakPtr<BluetoothRemoteGATTServer> m_gatt;
    HashMap<unsigned, WeakPtr<BluetoothRemoteGATTService, WeakPtrImplWithEventTargetData>> m_services;
    HashMap<unsigned, WeakPtr<BluetoothRemoteGATTCharacteristic, WeakPtrImplWithEventTargetData>> m_characteristics;
    Timer m_timer;
    uint64_t m_connectAttempt { 0 };
    bool m_connected { false }, m_connecting { false }, m_forgotten { false }, m_stopped { false }, m_polling { false };
};
}
SPECIALIZE_TYPE_TRAITS_EVENTTARGET(BluetoothDevice)
#endif
