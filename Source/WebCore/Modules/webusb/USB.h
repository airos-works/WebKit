/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WEBUSB)
#include "ActiveDOMObject.h"
#include "EventTarget.h"
#include "EventTargetInterfaces.h"
#include "IDLTypes.h"
#include "JSDOMPromiseDeferredForward.h"
#include "Timer.h"
#include "USBDevice.h"
#include "USBDeviceRequestOptions.h"
#include <wtf/CompletionHandler.h>
#include <wtf/HashMap.h>
#include <wtf/text/StringHash.h>

namespace WebCore {
class USB final : public RefCounted<USB>, public EventTarget, public ActiveDOMObject {
    WTF_MAKE_TZONE_ALLOCATED(USB);
public:
    static Ref<USB> create(Document&);
    ~USB();
    void ref() const final { RefCounted::ref(); }
    void deref() const final { RefCounted::deref(); }
    USING_CAN_MAKE_WEAKPTR(EventTarget);
    ScriptExecutionContext* scriptExecutionContext() const final { return ActiveDOMObject::scriptExecutionContext(); }
    void getDevices(DOMPromiseDeferred<IDLSequence<IDLInterface<USBDevice>>>&&);
    void requestDevice(USBDeviceRequestOptions&&, DOMPromiseDeferred<IDLInterface<USBDevice>>&&);
    using Completion = CompletionHandler<void(ExceptionOr<Ref<JSON::Object>>&&, Vector<uint8_t>&&)>;
    static void perform(Document*, Ref<JSON::Object>&&, Vector<uint8_t>&&, Completion&&);
private:
    explicit USB(Document&);
    EventTargetInterfaceType eventTargetInterface() const final { return EventTargetInterfaceType::USB; }
    void refEventTarget() final { ref(); }
    void derefEventTarget() final { deref(); }
    void stop() final;
    void suspend(ReasonForSuspension) final;
    void resume() final;
    void eventListenersDidChange() final;
    bool virtualHasPendingActivity() const final;
    void pollDevices();
    Ref<USBDevice> device(Ref<JSON::Object>&&);
    Document* document() const;
    Timer m_pollTimer;
    HashMap<String, Ref<USBDevice>> m_devices;
    HashSet<String> m_connected;
    bool m_polling { false };
    bool m_stopped { false };
};
} // namespace WebCore
SPECIALIZE_TYPE_TRAITS_EVENTTARGET(USB)
#endif
