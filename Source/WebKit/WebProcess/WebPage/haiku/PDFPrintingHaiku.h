#pragma once

#include <WebCore/IntSize.h>
#include <WebCore/SharedMemory.h>
#include <wtf/CompletionHandler.h>

namespace WebCore { class PDFJSDocument; }

namespace WebKit {
struct PrintInfo;

void drawPDFPagesForPrintingHaiku(WebCore::PDFJSDocument&, const PrintInfo&, uint32_t first, uint32_t count, float rasterScale,
    CompletionHandler<void(std::optional<WebCore::SharedMemoryHandle>&&, uint32_t, WebCore::IntSize)>&&);
}
