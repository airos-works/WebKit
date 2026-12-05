/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WEBUSB)
#include "Event.h"
#include "USBDevice.h"
namespace WebCore {
class USBConnectionEvent final : public Event {
    WTF_MAKE_TZONE_ALLOCATED(USBConnectionEvent);
public:
    struct Init : EventInit { Ref<USBDevice> device; };
    static Ref<USBConnectionEvent> create(const AtomString& type, Init&& init, IsTrusted trusted = IsTrusted::No)
    { return adoptRef(*new USBConnectionEvent(type, WTF::move(init), trusted)); }
    USBDevice& device() const { return m_device; }
private:
    USBConnectionEvent(const AtomString& type, Init&& init, IsTrusted trusted)
        : Event(EventInterfaceType::USBConnectionEvent, type, WTF::move(init), trusted), m_device(WTF::move(init.device)) { }
    Ref<USBDevice> m_device;
};
}
#endif
