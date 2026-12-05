/*
 * Copyright (C) 2008 Apple Inc. All rights reserved.
 * Copyright (C) 2017 Sony Interactive Entertainment Inc.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#pragma once

#include "FormData.h"
#include <wtf/FileHandle.h>
#include <wtf/Vector.h>

namespace WebCore {

class CurlFormDataStream {
public:
    explicit CurlFormDataStream(const RefPtr<FormData>&);
    WEBCORE_EXPORT ~CurlFormDataStream();

    void clean();

    const Vector<uint8_t>* getPostData();
    unsigned long long totalSize();

    std::optional<size_t> read(char*, size_t);
    // Back to the start, so curl can send the body again (an HTTP/2 stream the
    // server refused, a 307/308 redirect). A streamed body cannot be.
    bool rewind();
    unsigned long long totalReadSize() { return m_totalReadSize; }

    // A body that is a ReadableStream (fetch upload streaming, #178): it has
    // no known length, and a read can find no bytes yet (wouldBlock) before
    // the page sends more.
    WEBCORE_EXPORT PendingStreamState* pendingStream() const;
    bool isPendingStream() const { return pendingStream(); }
    bool wouldBlock() const { return m_wouldBlock; }

private:
    std::optional<size_t> readFromFile(const FormDataElement::EncodedFileData&, char*, size_t);
    std::optional<size_t> readFromData(const Vector<uint8_t>&, char*, size_t);

    const RefPtr<FormData> m_formData;

    std::unique_ptr<Vector<uint8_t>> m_postData;
    bool m_isContentLengthUpdated { false };
    unsigned long long m_totalSize { 0 };
    unsigned long long m_totalReadSize { 0 };

    size_t m_elementPosition { 0 };

    FileSystem::FileHandle m_fileHandle;
    size_t m_dataOffset { 0 };
    bool m_wouldBlock { false };
};

} // namespace WebCore
