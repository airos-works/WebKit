/* Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include "WebColorPicker.h"
#include <InterfaceDefs.h>
#include <WebCore/Color.h>
#include <memory>
#include <optional>
#include <wtf/Vector.h>

struct rgb_color;
namespace WebKit {
class NativeColorPickerHaiku;
struct WebViewStateHaiku;
class WebColorPickerHaiku final : public WebColorPicker {
public:
    static Ref<WebColorPickerHaiku> create(WebPageProxy&, std::shared_ptr<WebViewStateHaiku>, Vector<WebCore::Color>&&, std::optional<WebCore::FrameIdentifier>);
    ~WebColorPickerHaiku() override;
    void endPicker() override;
    void setSelectedColor(const WebCore::Color&) override;
    void showColorPicker(const WebCore::Color&, const WebCore::IntRect&) override;
private:
    WebColorPickerHaiku(WebPageProxy&, std::shared_ptr<WebViewStateHaiku>, Vector<WebCore::Color>&&, std::optional<WebCore::FrameIdentifier>);
    void complete(std::optional<rgb_color>);
    void invalidate();
    struct CompletionState;
    const std::weak_ptr<WebViewStateHaiku> m_state;
    Vector<WebCore::Color> m_suggestions;
    std::shared_ptr<CompletionState> m_completion;
    std::unique_ptr<NativeColorPickerHaiku> m_native;
};
}
