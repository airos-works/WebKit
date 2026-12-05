/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#if ENABLE(GENERIC_SENSORS)

#include "DOMException.h"
#include "Event.h"
#include <wtf/text/AtomString.h>

namespace WebCore {

class SensorErrorEvent final : public Event {
    WTF_MAKE_TZONE_ALLOCATED(SensorErrorEvent);
public:
    struct Init : EventInit {
        RefPtr<DOMException> error;
    };

    static Ref<SensorErrorEvent> create(const AtomString& type, const Init& initializer, IsTrusted isTrusted = IsTrusted::No)
    {
        return adoptRef(*new SensorErrorEvent(type, initializer, isTrusted));
    }

    static Ref<SensorErrorEvent> create(const AtomString& type, Ref<DOMException>&& error)
    {
        return adoptRef(*new SensorErrorEvent(type, WTF::move(error)));
    }

    DOMException& error() const { return m_error.get(); }

private:
    SensorErrorEvent(const AtomString&, const Init&, IsTrusted);
    SensorErrorEvent(const AtomString&, Ref<DOMException>&&);

    const Ref<DOMException> m_error;
};

} // namespace WebCore

#endif // ENABLE(GENERIC_SENSORS)
