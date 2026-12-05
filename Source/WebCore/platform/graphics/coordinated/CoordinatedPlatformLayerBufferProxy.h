/*
 * Copyright (C) 2015, 2025 Igalia S.L.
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

#pragma once

#if USE(COORDINATED_GRAPHICS)
#include <wtf/Function.h>
#include <wtf/Lock.h>
#include <wtf/MainThread.h>
#include <wtf/MonotonicTime.h>
#include <wtf/RefPtr.h>
#include <wtf/RunLoop.h>
#include <wtf/ThreadSafeRefCounted.h>
#include <wtf/Vector.h>

#if !USE(TEXTURE_MAPPER)
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <skia/gpu/ganesh/GrContextThreadSafeProxy.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END
#endif

namespace WebCore {
class CoordinatedPlatformLayer;
class CoordinatedPlatformLayerBuffer;
class IntSize;
class TextureMapperLayer;

class CoordinatedPlatformLayerBufferProxy final : public ThreadSafeRefCounted<CoordinatedPlatformLayerBufferProxy> {
public:
    static Ref<CoordinatedPlatformLayerBufferProxy> create(Ref<CoordinatedPlatformLayer>&&);
    ~CoordinatedPlatformLayerBufferProxy();

    void invalidate();
#if USE(SUMMIT)
    // invalidate() for a layer that is going away with its GraphicsLayer;
    // see acceptsDisplayBufferHaiku(). A layer the page keeps without the
    // video (setContentsToMediaPlayer(nullptr)) must not get frames again.
    void invalidateKeepingLayerHaiku();
#endif
    bool isValid() const { return !!m_layer; }

    std::unique_ptr<CoordinatedPlatformLayerBuffer> takePendingBuffer();
    void setInitialDisplayBuffer(std::unique_ptr<CoordinatedPlatformLayerBuffer>&&);
    void setDisplayBuffer(std::unique_ptr<CoordinatedPlatformLayerBuffer>&&);
#if USE(SUMMIT)
    // As setDisplayBuffer(); true when it replaced a buffer the compositor
    // never showed, while it was showing this layer's buffers.
    bool setDisplayBufferHaiku(std::unique_ptr<CoordinatedPlatformLayerBuffer>&&);
    // The page replaced the video's layer (YouTube does, two or three times
    // as a video starts). The compositor goes on showing the old layer until
    // the page's next rendering update brings in the new one, which a busy
    // page holds back for 250 ms and more: the picture stood still that long.
    // A proxy that took over from the previous one hands each frame to the
    // old layers too (makeBuffer() is called again for each) until the
    // compositor took a frame from the new layer, for 2 s at most. All of
    // them: YouTube replaces the layer again before the first replacement
    // is shown, and which of them a rendering update brings in can't be
    // told beforehand (a layer not taking frames may not be in yet, or no
    // longer). SUMMIT_VIDEO_LAYER_HANDOVER=0 turns this off.
    // An invalidated proxy (the page removed its layer and has not made the
    // next one yet: that comes with a rendering update, 500 ms later on
    // YouTube) goes on handing frames to its old layer, which the compositor
    // shows until that update, for 2 s at most.
    bool acceptsDisplayBufferHaiku() const;
    void takeOverFromHaiku(CoordinatedPlatformLayerBufferProxy& previous);
    bool setDisplayBufferHaiku(const Function<std::unique_ptr<CoordinatedPlatformLayerBuffer>()>& makeBuffer);
#endif

#if ENABLE(VIDEO) && USE(GSTREAMER_GL)
    enum class ShouldWait : bool { No, Yes };
    void dropCurrentBufferWhilePreservingTexture(ShouldWait);
#endif

#if !USE(TEXTURE_MAPPER)
    sk_sp<GrContextThreadSafeProxy> threadSafeGrContext() const;
#endif

private:
    explicit CoordinatedPlatformLayerBufferProxy(Ref<CoordinatedPlatformLayer>&&);

    RefPtr<CoordinatedPlatformLayer> m_layer;
#if USE(SUMMIT)
    mutable Lock m_handoverLockHaiku;
    // The layer this proxy had before invalidate(), for a successor to take over.
    RefPtr<CoordinatedPlatformLayer> m_invalidatedLayerHaiku WTF_GUARDED_BY_LOCK(m_handoverLockHaiku);
    MonotonicTime m_invalidatedAtHaiku WTF_GUARDED_BY_LOCK(m_handoverLockHaiku);
    Vector<Ref<CoordinatedPlatformLayer>, 2> m_predecessorLayersHaiku WTF_GUARDED_BY_LOCK(m_handoverLockHaiku);
    MonotonicTime m_tookOverAtHaiku WTF_GUARDED_BY_LOCK(m_handoverLockHaiku);
    unsigned m_framesSinceTakeOverHaiku WTF_GUARDED_BY_LOCK(m_handoverLockHaiku) { 0 };
#endif
    std::unique_ptr<CoordinatedPlatformLayerBuffer> m_pendingBuffer WTF_GUARDED_BY_CAPABILITY(mainThread);
#if ENABLE(VIDEO) && USE(GSTREAMER)
    RefPtr<RunLoop> m_compositingRunLoop;
#endif
};

} // namespace WebCore

#endif // USE(COORDINATED_GRAPHICS)
