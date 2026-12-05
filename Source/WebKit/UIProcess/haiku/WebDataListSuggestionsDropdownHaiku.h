/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include "WebDataListSuggestionsDropdown.h"
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace WebKit {
class NativeDataListSuggestionsHaiku;
struct WebViewStateHaiku;
class WebDataListSuggestionsDropdownHaiku final : public WebDataListSuggestionsDropdown {
public:
    static Ref<WebDataListSuggestionsDropdownHaiku> create(WebPageProxy&, std::shared_ptr<WebViewStateHaiku>);
    ~WebDataListSuggestionsDropdownHaiku() override;
    void handleKeydownWithIdentifier(const String&) override;
    void close() override;
private:
    WebDataListSuggestionsDropdownHaiku(WebPageProxy&, std::shared_ptr<WebViewStateHaiku>);
    void platformShow(WebCore::DataListSuggestionInformation&&) override;
    void invalidate();
    void complete(std::optional<std::string>, uint64_t);
    struct CompletionState;
    const std::weak_ptr<WebViewStateHaiku> m_state;
    std::shared_ptr<CompletionState> m_completion;
    std::unique_ptr<NativeDataListSuggestionsHaiku> m_native;
    std::vector<std::string> m_values;
    uint64_t m_generation { 0 };
};
}
