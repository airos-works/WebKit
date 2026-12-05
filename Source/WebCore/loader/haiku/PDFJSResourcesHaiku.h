/* Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include <cstddef>
#include <string_view>

namespace WebCore {
// Generated from WebKit's pinned PDF.js distribution; never from a URL path
// on the filesystem. Each member is compressed independently with zlib.
struct PDFJSResourceHaiku {
    std::string_view path;
    const char* mimeType;
    const unsigned char* bytes;
    size_t compressedSize;
    size_t size;
};
const PDFJSResourceHaiku* findPDFJSResourceHaiku(std::string_view);
}
