/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WEBUSB)
#include "Event.h"
#include "HIDDevice.h"
#include <JavaScriptCore/DataView.h>
namespace WebCore {
class HIDInputReportEvent final : public Event {
    WTF_MAKE_TZONE_ALLOCATED(HIDInputReportEvent);
public:
    static Ref<HIDInputReportEvent> create(const AtomString& type, HIDDevice& device, uint8_t reportId, Ref<JSC::DataView>&& data)
    { return adoptRef(*new HIDInputReportEvent(type, device, reportId, WTF::move(data))); }
    HIDDevice& device() const { return m_device; }
    uint8_t reportId() const { return m_reportId; }
    JSC::DataView& data() const { return m_data; }
private:
    HIDInputReportEvent(const AtomString& type, HIDDevice& device, uint8_t reportId, Ref<JSC::DataView>&& data)
        : Event(EventInterfaceType::HIDInputReportEvent, type, CanBubble::No, IsCancelable::No)
        , m_device(device), m_reportId(reportId), m_data(WTF::move(data)) { }
    Ref<HIDDevice> m_device;
    uint8_t m_reportId;
    Ref<JSC::DataView> m_data;
};
}
#endif
