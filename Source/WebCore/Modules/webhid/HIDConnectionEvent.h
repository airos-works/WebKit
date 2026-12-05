/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WEBUSB)
#include "Event.h"
#include "HIDDevice.h"
namespace WebCore {
class HIDConnectionEvent final : public Event {
    WTF_MAKE_TZONE_ALLOCATED(HIDConnectionEvent);
public:
    struct Init : EventInit { Ref<HIDDevice> device; };
    static Ref<HIDConnectionEvent> create(const AtomString& type, Init&& init, IsTrusted trusted = IsTrusted::No)
    { return adoptRef(*new HIDConnectionEvent(type, WTF::move(init), trusted)); }
    HIDDevice& device() const { return m_device; }
private:
    HIDConnectionEvent(const AtomString& type, Init&& init, IsTrusted trusted)
        : Event(EventInterfaceType::HIDConnectionEvent, type, WTF::move(init), trusted), m_device(WTF::move(init.device)) { }
    Ref<HIDDevice> m_device;
};
}
#endif
