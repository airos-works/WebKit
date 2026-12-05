/* Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include "WebDateTimePicker.h"
#include <memory>
#include <optional>
#include <string>

namespace WebKit {
class NativeDateTimePickerHaiku;
struct WebViewStateHaiku;
class WebDateTimePickerHaiku final : public WebDateTimePicker {
public:
    static Ref<WebDateTimePickerHaiku> create(WebPageProxy&, std::shared_ptr<WebViewStateHaiku>);
    ~WebDateTimePickerHaiku() override;
    void endPicker() override;
private:
    WebDateTimePickerHaiku(WebPageProxy&, std::shared_ptr<WebViewStateHaiku>);
    void platformShowDateTimePicker(WebCore::DateTimeChooserParameters&&) override;
    void invalidate();
    void complete(std::optional<std::string>);
    struct CompletionState;
    const std::weak_ptr<WebViewStateHaiku> m_state;
    std::shared_ptr<CompletionState> m_completion;
    std::unique_ptr<NativeDateTimePickerHaiku> m_native;
};
}
