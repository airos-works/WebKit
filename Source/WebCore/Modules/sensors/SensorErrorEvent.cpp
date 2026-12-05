/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "SensorErrorEvent.h"

#if ENABLE(GENERIC_SENSORS)

#include <wtf/TZoneMallocInlines.h>

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(SensorErrorEvent);

SensorErrorEvent::SensorErrorEvent(const AtomString& type, const Init& initializer, IsTrusted isTrusted)
    : Event(EventInterfaceType::SensorErrorEvent, type, initializer, isTrusted)
    , m_error(*initializer.error)
{
}

SensorErrorEvent::SensorErrorEvent(const AtomString& type, Ref<DOMException>&& error)
    : Event(EventInterfaceType::SensorErrorEvent, type, CanBubble::No, IsCancelable::No)
    , m_error(WTF::move(error))
{
}

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS)
