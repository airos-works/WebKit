/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WEB_BLUETOOTH)
#include "ActiveDOMObject.h"
#include "EventTarget.h"
#include "EventTargetInterfaces.h"
#include "ExceptionOr.h"
#include "IDLTypes.h"
#include "JSDOMPromiseDeferredForward.h"
#include "RequestDeviceOptions.h"
#include "Timer.h"
#include <wtf/CompletionHandler.h>
#include <wtf/HashMap.h>
#include <wtf/JSONValues.h>
#include <wtf/text/StringHash.h>
namespace WebCore {
class BluetoothDevice;
class Document;
class Bluetooth final : public RefCounted<Bluetooth>, public EventTarget, public ActiveDOMObject {
    WTF_MAKE_TZONE_ALLOCATED(Bluetooth);
public:
    static Ref<Bluetooth> create(Document&);
    ~Bluetooth();
    void ref() const final { RefCounted::ref(); }
    void deref() const final { RefCounted::deref(); }
    USING_CAN_MAKE_WEAKPTR(EventTarget);
    ScriptExecutionContext* scriptExecutionContext() const final { return ActiveDOMObject::scriptExecutionContext(); }
    void getAvailability(DOMPromiseDeferred<IDLBoolean>&&);
    void getDevices(DOMPromiseDeferred<IDLSequence<IDLInterface<BluetoothDevice>>>&&);
    void requestDevice(RequestDeviceOptions&&, DOMPromiseDeferred<IDLInterface<BluetoothDevice>>&&);
    BluetoothDevice* referringDevice() const { return nullptr; }
    using Completion = CompletionHandler<void(ExceptionOr<Ref<JSON::Object>>&&, Vector<uint8_t>&&, std::optional<bool> connected)>;
    static void perform(Document*, Ref<JSON::Object>&&, Vector<uint8_t>&&, Completion&&);
private:
    explicit Bluetooth(Document&);
    EventTargetInterfaceType eventTargetInterface() const final { return EventTargetInterfaceType::Bluetooth; }
    void refEventTarget() final { ref(); }
    void derefEventTarget() final { deref(); }
    void stop() final;
    void suspend(ReasonForSuspension) final;
    void resume() final;
    void eventListenersDidChange() final;
    bool virtualHasPendingActivity() const final;
    void pollAvailability();
    Ref<BluetoothDevice> device(Ref<JSON::Object>&&);
    Document* document() const;
    Timer m_timer;
    HashMap<String, Ref<BluetoothDevice>> m_devices;
    std::optional<bool> m_available;
    bool m_polling { false }, m_stopped { false };
};
}
SPECIALIZE_TYPE_TRAITS_EVENTTARGET(Bluetooth)
#endif
