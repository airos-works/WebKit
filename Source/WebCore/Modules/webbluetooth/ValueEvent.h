/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#if ENABLE(WEB_BLUETOOTH)
#include "Event.h"
#include "JSValueInWrappedObject.h"
namespace WebCore {
class ValueEvent final : public Event {
    WTF_MAKE_TZONE_ALLOCATED(ValueEvent);
public:
    struct Init : EventInit { JSC::JSValue value; };
    static Ref<ValueEvent> create(JSC::JSGlobalObject&, const AtomString&, Init&&, IsTrusted = IsTrusted::No);
    static Ref<ValueEvent> createAvailability(bool);
    const JSValueInWrappedObject& value() const { return m_value; }
    JSValueInWrappedObject& cachedValue() { return m_cachedValue; }
    std::optional<bool> nativeValue() const { return m_nativeValue; }
private:
    ValueEvent(JSC::JSGlobalObject&, const AtomString&, Init&&, IsTrusted);
    explicit ValueEvent(bool);
    JSValueInWrappedObject m_value, m_cachedValue;
    std::optional<bool> m_nativeValue;
};
}
#endif
