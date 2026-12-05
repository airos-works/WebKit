/* Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include <WebCore/DateComponents.h>
#include <WebCore/StepRange.h>
#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>
#include <wtf/text/CString.h>
#include <wtf/text/WTFString.h>

namespace WebKit {
// Value-only parsing and constraint checks. These helpers do not access a
// document, page, locale, or chooser client and may run on the native looper.
struct DateTimeValueHaiku {
    using Type = WebCore::DateComponentsType;
    Type type { Type::Invalid };
    std::string current;
    std::vector<std::string> suggestions;
    double minimum { 0 }, maximum { 0 }, step { 1 }, stepBase { 0 };

    std::optional<WebCore::DateComponents> parse(const std::string& text) const
    {
        if (text.size() > 64) return std::nullopt;
        auto value = String::fromUTF8(text);
        using D = WebCore::DateComponents;
        switch (type) {
        case Type::Date: return D::fromParsingDate(value);
        case Type::Month: return D::fromParsingMonth(value);
        case Type::Week: return D::fromParsingWeek(value);
        case Type::Time: return D::fromParsingTime(value);
        case Type::DateTimeLocal: return D::fromParsingDateTimeLocal(value);
        default: return std::nullopt;
        }
    }
    static std::string text(const WebCore::DateComponents& value)
    {
        auto bytes = makeUTF8CString(value.toString());
        return { bytes.legacyCStringPointer(), bytes.length() };
    }
    double number(const WebCore::DateComponents& value) const
    {
        return type == Type::Month ? value.monthsSinceEpoch() : value.millisecondsSinceEpoch();
    }
    const char* format() const
    {
        switch (type) {
        case Type::Date: return "YYYY-MM-DD";
        case Type::Month: return "YYYY-MM";
        case Type::Week: return "YYYY-Www (ISO week)";
        case Type::Time: return "HH:mm, optionally :ss or :ss.sss";
        case Type::DateTimeLocal: return "YYYY-MM-DDTHH:mm, optionally :ss or :ss.sss";
        default: return "";
        }
    }
    // Empty values remain possible even for required inputs, like typing in
    // the field; the form retains responsibility for required validation.
    std::string error(const std::string& value) const
    {
        if (value.empty()) return { };
        if (!std::isfinite(minimum) || !std::isfinite(maximum) || !std::isfinite(stepBase)
            || !std::isfinite(step) || step <= 0) return "This field has invalid constraints.";
        auto components = parse(value);
        if (!components) return std::string("Use ") + format() + ".";
        const auto numeric = number(*components);
        if (!std::isfinite(numeric)) return "This value is outside the supported calendar.";
        bool outside = numeric < minimum || numeric > maximum;
        if (type == Type::Time && minimum > maximum)
            outside = numeric < minimum && numeric > maximum;
        if (outside) return "This value is outside the field's allowed range.";
        // Reuse the same decimal step arithmetic as the HTML controls.
        using namespace WebCore;
        StepRange range(Decimal::fromDouble(stepBase), RangeLimitations::Valid,
            Decimal::fromDouble(std::min(minimum, maximum)), Decimal::fromDouble(std::max(minimum, maximum)),
            Decimal::fromDouble(step), { 1, 0, 1, StepRange::StepValueShouldBe::ScaledInteger });
        if (range.stepMismatch(Decimal::fromDouble(numeric)))
            return "This value does not match the field's allowed interval.";
        return { };
    }
};
}
