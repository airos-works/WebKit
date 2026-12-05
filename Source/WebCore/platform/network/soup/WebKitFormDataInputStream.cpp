/*
 * Copyright (C) 2021 Igalia S.L.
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
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "WebKitFormDataInputStream.h"

#include "BlobData.h"
#if USE(SUMMIT)
#include "PendingStreamState.h"
#include <wtf/Lock.h>
#include <wtf/ThreadSafeRefCounted.h>
#endif
#include <wtf/FileSystem.h>
#include <wtf/glib/GLibExtras.h>
#include <wtf/glib/WTFGType.h>

using namespace WebCore;

#if USE(SUMMIT)
// A body that is a ReadableStream (fetch upload streaming): the page's chunks
// as they come, read without blocking; a read finds none yet until the page
// sends more, and the source libsoup waits on wakes when it does. (As air/OS's
// CurlFormDataStream: the length is unknown, so HTTP/2 data frames or HTTP/1.1
// chunks.)
struct PendingStreamWaiter : ThreadSafeRefCounted<PendingStreamWaiter> {
    Lock lock;
    GRefPtr<GSource> source WTF_GUARDED_BY_LOCK(lock);
    void wake()
    {
        Locker locker { lock };
        if (source)
            g_source_set_ready_time(source.get(), 0);
    }
};
#endif

struct _WebKitFormDataInputStreamPrivate {
    RefPtr<FormData> formData;
    GRefPtr<GInputStream> currentStream;
    unsigned nextIndex;
    long long currentStreamRangeLength;
    bool canPoll;
#if USE(SUMMIT)
    // The pending stream is the current element.
    RefPtr<PendingStreamState> pendingStream;
    RefPtr<PendingStreamWaiter> pendingWaiter;
#endif
};

static void webkitFormDataInputStreamPollableInterfaceInit(GPollableInputStreamInterface*);

WEBKIT_DEFINE_TYPE_WITH_CODE(WebKitFormDataInputStream, webkit_form_data_input_stream, G_TYPE_INPUT_STREAM,
    G_IMPLEMENT_INTERFACE(G_TYPE_POLLABLE_INPUT_STREAM, webkitFormDataInputStreamPollableInterfaceInit))

static bool webkitFormDataInputStreamCreateNextStream(WebKitFormDataInputStream* stream, GCancellable* cancellable)
{
    auto* priv = stream->priv;
    if (priv->currentStream) {
        g_input_stream_close(G_INPUT_STREAM(priv->currentStream.get()), cancellable, nullptr);
        priv->currentStream = nullptr;
        priv->currentStreamRangeLength = BlobDataItem::toEndOfFile;
    }
#if USE(SUMMIT)
    if (RefPtr pending = std::exchange(priv->pendingStream, nullptr))
        pending->clearDataAvailableHandler();
#endif

    const auto& elements = priv->formData->elements();
    if (elements.size() == priv->nextIndex)
        return true;

    const auto& element = elements[priv->nextIndex++];
    switchOn(element.data,
        [priv] (const Vector<uint8_t>& data) {
            GRefPtr bytes = gBytesNewStatic(data.span());
            priv->currentStream = adoptGRef(g_memory_input_stream_new_from_bytes(bytes.get()));
        }, [priv, cancellable] (const FormDataElement::EncodedFileData& fileData) {
            if (fileData.fileModificationTimeMatchesExpectation()) {
                GRefPtr<GFile> file = gFileNewForPath(FileSystem::fileSystemRepresentation(fileData.filename));
                priv->currentStream = adoptGRef(G_INPUT_STREAM(g_file_read(file.get(), cancellable, nullptr)));
                if (G_IS_SEEKABLE(priv->currentStream.get()) && fileData.fileStart > 0)
                    g_seekable_seek(G_SEEKABLE(priv->currentStream.get()), fileData.fileStart, G_SEEK_SET, cancellable, nullptr);
                if (priv->currentStream)
                    priv->currentStreamRangeLength = fileData.fileLength;
            }
        }, [] (const FormDataElement::EncodedBlobData&) {
            ASSERT_NOT_REACHED();
        }, [priv] (const FormDataElement::PendingStreamData&) {
#if USE(SUMMIT)
            priv->pendingStream = priv->formData->pendingStreamState();
            if (RefPtr pending = priv->pendingStream) {
                priv->pendingWaiter = adoptRef(*new PendingStreamWaiter);
                pending->setDataAvailableHandler([waiter = Ref { *priv->pendingWaiter }] {
                    waiter->wake();
                });
            }
#else
            ASSERT_NOT_REACHED();
#endif
        }
    );

#if USE(SUMMIT)
    if (priv->pendingStream)
        return true;
#endif
    return !!priv->currentStream;
}

#if USE(SUMMIT)
// Reads the page's stream: bytes, 0 at its end (the next element follows), or
// -1 with G_IO_ERROR_WOULD_BLOCK until the page sends more.
static gssize webkitFormDataInputStreamReadPending(WebKitFormDataInputStream* stream, void* buffer, gsize count, GError** error)
{
    RefPtr pending = stream->priv->pendingStream;
    auto result = pending->readInto(std::span { static_cast<uint8_t*>(buffer), count });
    if (!result) {
        // The page's stream errored (a chunk that is not a Uint8Array).
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "The request body stream failed");
        return -1;
    }
    auto [bytes, ended] = *result;
    if (bytes || ended)
        return bytes;
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK, "Waiting for the request body stream");
    return -1;
}
#endif

static gssize webkitFormDataInputStreamRead(GInputStream* input, void* buffer, gsize count, GCancellable* cancellable, GError** error)
{
    auto* stream = WEBKIT_FORM_DATA_INPUT_STREAM(input);
    auto* priv = stream->priv;
#if USE(SUMMIT)
    if (!priv->currentStream && !priv->pendingStream)
#else
    if (!priv->currentStream)
#endif
        while (!webkitFormDataInputStreamCreateNextStream(stream, cancellable)) { }

#if USE(SUMMIT)
    while (priv->currentStream || priv->pendingStream) {
        if (priv->pendingStream) {
            auto bytesRead = webkitFormDataInputStreamReadPending(stream, buffer, count, error);
            if (bytesRead)
                return bytesRead;
            while (!webkitFormDataInputStreamCreateNextStream(stream, cancellable)) { }
            continue;
        }
#else
    while (priv->currentStream) {
#endif
        auto bytesToRead = count;
        if (priv->currentStreamRangeLength != BlobDataItem::toEndOfFile && static_cast<unsigned long long>(priv->currentStreamRangeLength) < count)
            bytesToRead = priv->currentStreamRangeLength;

        auto bytesRead = g_input_stream_read(priv->currentStream.get(), buffer, bytesToRead, cancellable, error);
        if (bytesRead == -1)
            return bytesRead;

        if (bytesRead) {
            if (priv->currentStreamRangeLength != BlobDataItem::toEndOfFile)
                priv->currentStreamRangeLength -= bytesRead;
            return bytesRead;
        }

        while (!webkitFormDataInputStreamCreateNextStream(stream, cancellable)) { }
    }

    return 0;
}

static gboolean webkitFormDataInputStreamClose(GInputStream* input, GCancellable* cancellable, GError**)
{
    auto* priv = WEBKIT_FORM_DATA_INPUT_STREAM(input)->priv;
    if (priv->currentStream) {
        g_input_stream_close(G_INPUT_STREAM(priv->currentStream.get()), cancellable, nullptr);
        priv->currentStream = nullptr;
        priv->currentStreamRangeLength = BlobDataItem::toEndOfFile;
    }
    priv->nextIndex = priv->formData->elements().size();
#if USE(SUMMIT)
    if (RefPtr pending = std::exchange(priv->pendingStream, nullptr))
        pending->clearDataAvailableHandler();
#endif

    return TRUE;
}

static void webkit_form_data_input_stream_class_init(WebKitFormDataInputStreamClass* klass)
{
    auto* inputStreamClass = G_INPUT_STREAM_CLASS(klass);
    inputStreamClass->read_fn = webkitFormDataInputStreamRead;
    inputStreamClass->close_fn = webkitFormDataInputStreamClose;
}

GRefPtr<GInputStream> webkitFormDataInputStreamNew(Ref<FormData>&& formData)
{
    auto* stream = WEBKIT_FORM_DATA_INPUT_STREAM(g_object_new(WEBKIT_TYPE_FORM_DATA_INPUT_STREAM, nullptr));
    stream->priv->formData = WTF::move(formData);
    stream->priv->currentStreamRangeLength = BlobDataItem::toEndOfFile;

    // GFileInputStream is not pollable, so the stream is only pollable if FormData doesn't contain EncodedFileData elements.
    stream->priv->canPoll = true;
    for (const auto& element : stream->priv->formData->elements()) {
        if (std::holds_alternative<FormDataElement::EncodedFileData>(element.data)) {
            stream->priv->canPoll = false;
            break;
        }
    }

    return adoptGRef(G_INPUT_STREAM((stream)));
}

GBytes* webkitFormDataInputStreamReadAll(WebKitFormDataInputStream* stream)
{
    g_return_val_if_fail(WEBKIT_IS_FORM_DATA_INPUT_STREAM(stream), nullptr);

    GRefPtr<GOutputStream> outputStream = adoptGRef(g_memory_output_stream_new(nullptr, 0, g_realloc, g_free));
    auto bytesWritten = g_output_stream_splice(outputStream.get(), G_INPUT_STREAM(stream),
        static_cast<GOutputStreamSpliceFlags>(G_OUTPUT_STREAM_SPLICE_CLOSE_SOURCE | G_OUTPUT_STREAM_SPLICE_CLOSE_TARGET), nullptr, nullptr);
    if (bytesWritten <= 0)
        return nullptr;

    return g_memory_output_stream_steal_as_bytes(G_MEMORY_OUTPUT_STREAM(outputStream.get()));
}

static gboolean webkitFormDataInputStreamCanPoll(GPollableInputStream* stream)
{
    auto* priv = WEBKIT_FORM_DATA_INPUT_STREAM(stream)->priv;
    return priv->canPoll;
}

static gboolean webkitFormDataInputStreamIsReadable(GPollableInputStream* stream)
{
    auto* priv = WEBKIT_FORM_DATA_INPUT_STREAM(stream)->priv;
#if USE(SUMMIT)
    if (RefPtr pending = priv->pendingStream)
        return pending->hasReadyData();
    // The next element may be the page's stream, with nothing in it yet.
    if (!priv->currentStream && priv->nextIndex < priv->formData->elements().size()
        && std::holds_alternative<FormDataElement::PendingStreamData>(priv->formData->elements()[priv->nextIndex].data)) {
        if (RefPtr pending = priv->formData->pendingStreamState())
            return pending->hasReadyData();
    }
#endif
    return priv->currentStream || priv->nextIndex < priv->formData->elements().size();
}

#if USE(SUMMIT)
static gboolean pendingStreamSourceDispatch(GSource* source, GSourceFunc callback, gpointer userData)
{
    g_source_set_ready_time(source, -1);
    return callback ? callback(userData) : G_SOURCE_CONTINUE;
}

static GSourceFuncs pendingStreamSourceFuncs = {
    nullptr, // prepare
    nullptr, // check
    pendingStreamSourceDispatch,
    nullptr, // finalize
    nullptr, // closure_callback
    nullptr, // closure_marshal
};
#endif

static GSource* webkitFormDataInputStreamCreateSource(GPollableInputStream* stream, GCancellable* cancellable)
{
#if USE(SUMMIT)
    // Waiting on the page's stream: ready when it sends more (or ends).
    auto* priv = WEBKIT_FORM_DATA_INPUT_STREAM(stream)->priv;
    if (!priv->currentStream && !priv->pendingStream && priv->nextIndex < priv->formData->elements().size()
        && std::holds_alternative<FormDataElement::PendingStreamData>(priv->formData->elements()[priv->nextIndex].data))
        webkitFormDataInputStreamCreateNextStream(WEBKIT_FORM_DATA_INPUT_STREAM(stream), nullptr);
    if (RefPtr waiter = priv->pendingStream ? priv->pendingWaiter : nullptr) {
        GRefPtr<GSource> base = adoptGRef(g_source_new(&pendingStreamSourceFuncs, sizeof(GSource)));
        {
            Locker locker { waiter->lock };
            waiter->source = base;
        }
        if (priv->pendingStream->hasReadyData())
            g_source_set_ready_time(base.get(), 0);
        return g_pollable_source_new_full(stream, base.get(), cancellable);
    }
#endif
    GRefPtr<GSource> base = adoptGRef(g_timeout_source_new(0));
    return g_pollable_source_new_full(stream, base.get(), cancellable);
}

#if USE(SUMMIT)
static gssize webkitFormDataInputStreamReadNonblocking(GPollableInputStream* pollable, void* buffer, gsize count, GError** error)
{
    auto* stream = WEBKIT_FORM_DATA_INPUT_STREAM(pollable);
    // Files are not pollable (canPoll), so no element here blocks but the
    // page's stream, which says so.
    return webkitFormDataInputStreamRead(G_INPUT_STREAM(stream), buffer, count, nullptr, error);
}
#endif

static void webkitFormDataInputStreamPollableInterfaceInit(GPollableInputStreamInterface* iface)
{
    iface->can_poll = webkitFormDataInputStreamCanPoll;
    iface->is_readable = webkitFormDataInputStreamIsReadable;
    iface->create_source = webkitFormDataInputStreamCreateSource;
#if USE(SUMMIT)
    iface->read_nonblocking = webkitFormDataInputStreamReadNonblocking;
#endif
}
