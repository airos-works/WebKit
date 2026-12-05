/*
 * Copyright (C) 2023 Igalia S.L.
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

#if USE(COORDINATED_GRAPHICS)

#if USE(LIBEPOXY)
#include <epoxy/egl.h>
#endif
#include "MessageReceiver.h"
#include "RendererBufferIdentifier.h"
#include <WebCore/Color.h>
#include <WebCore/CoordinatedCompositionReason.h>
#if USE(GBM) || OS(ANDROID)
#include <WebCore/DMABufBuffer.h>
#endif
#include <WebCore/Damage.h>
#include <WebCore/IntSize.h>
#include <atomic>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <skia/core/SkSurface.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END
#include <wtf/CheckedRef.h>
#include <wtf/Lock.h>
#include <wtf/RunLoop.h>
#include <wtf/TZoneMalloc.h>
#include <wtf/ThreadSafeRefCounted.h>
#include <wtf/WeakRef.h>
#include <wtf/unix/UnixFileDescriptor.h>

#if USE(GBM) || OS(ANDROID)
#include "RendererBufferFormat.h"
#endif

#if USE(GBM)
#include <WebCore/DRMDevice.h>
#include <WebCore/GBMDevice.h>
struct gbm_bo;
#endif

#if OS(ANDROID)
typedef struct AHardwareBuffer AHardwareBuffer;
#endif

#if USE(GBM) || OS(ANDROID)
typedef void *EGLImage;
#endif

#if USE(WPE_RENDERER)
struct wpe_renderer_backend_egl_target;
#endif

namespace WTF {
class RunLoop;
}

namespace WebCore {
class BitmapTexture;
class GLFence;
#if PLATFORM(HAIKU)
class GLContextState;
#endif
class ShareableBitmap;
class ShareableBitmapHandle;
}

namespace WebKit {
class AcceleratedSurface;
}

namespace WebKit {
#if PLATFORM(HAIKU)
class DirectPresenterHaiku;
#endif
class WebPage;

// Whether the target holds the frame it was meant to hold once rendering ends. A frame that painted
// nothing because the target was already current is still Valid.
enum class TargetContents : bool {
    // Nothing was drawn, so the next use of this target must repaint it in full.
    Invalid,
    Valid
};

class AcceleratedSurface final : public ThreadSafeRefCountedAndCanMakeThreadSafeWeakPtr<AcceleratedSurface, WTF::DestructionThread::MainRunLoop>, public CanMakeThreadSafeCheckedPtr<AcceleratedSurface>
#if PLATFORM(GTK) || ENABLE(WPE_PLATFORM) || PLATFORM(HAIKU)
    , public IPC::MessageReceiver
#endif
{
    WTF_MAKE_TZONE_ALLOCATED(AcceleratedSurface);
    WTF_OVERRIDE_DELETE_FOR_CHECKED_PTR(AcceleratedSurface);
public:
    enum class RenderingPurpose {
        Composited,
        NonComposited,
    };

    static Ref<AcceleratedSurface> create(WebPage&, Function<void()>&& frameCompleteHandler, RenderingPurpose);
    ~AcceleratedSurface();

#if PLATFORM(GTK) || ENABLE(WPE_PLATFORM) || PLATFORM(HAIKU)
    void ref() const final { ThreadSafeRefCountedAndCanMakeThreadSafeWeakPtr::ref(); }
    void deref() const final { ThreadSafeRefCountedAndCanMakeThreadSafeWeakPtr::deref(); }
#endif

    uint64_t window();
    uint64_t surfaceID() const { return m_id; }
    bool shouldPaintMirrored() const;

#if PLATFORM(GTK) || ENABLE(WPE_PLATFORM) || PLATFORM(HAIKU)
    bool usesGL() const { return m_renderingPurpose == RenderingPurpose::Composited || m_hardwareAccelerationEnabled; }
#elif PLATFORM(WPE)
    constexpr bool usesGL() const { return true; }
#endif

    SkCanvas* canvas();

    void willDestroyGLContext();
    void willRenderFrame(const WebCore::IntSize&);

    void didRenderFrame(TargetContents = TargetContents::Valid);
    void sendFrame();
#if USE(SUMMIT) && !USE(TEXTURE_MAPPER)
    // A frame that changed nothing on screen is not presented: its target goes back to the swap chain and nothing
    // is sent to the UI process. False when the frame has to go anyway (its target never showed a frame).
    bool discardUnchangedFrameSummit(TargetContents);
#endif

#if USE(TEXTURE_MAPPER)
    // The TextureMapper compositor (air/OS) clears the framebuffer it draws into with GL.
    void clear(const OptionSet<WebCore::CompositionReason>&);
#endif

    std::optional<SkColor> skiaClearColor(const OptionSet<WebCore::CompositionReason>&);

    void setDamageUsedForCompositing(bool used) { m_damageTracker.setDamageUsedForCompositing(used); }
    void setFrameDamage(WebCore::Damage&& damage) { m_damageTracker.recordFrameDamage(WTF::move(damage), SwapChainDamageTracker::AccumulateIntoSwapChain::Yes); }

    void setFrameDamageForPlatformOnly(WebCore::Damage&& damage) { m_damageTracker.recordFrameDamage(WTF::move(damage), SwapChainDamageTracker::AccumulateIntoSwapChain::No); }
    void setFrameDamageRectangleThreshold(unsigned threshold) { m_damageTracker.setRectangleThreshold(threshold); }
    const std::optional<WebCore::Damage>& frameDamage() const LIFETIME_BOUND { return m_damageTracker.frameDamage(); }
    const std::optional<WebCore::Damage>& renderTargetDamage();
#if PLATFORM(HAIKU)
    // Whether the frame being drawn collected its damage: then a frame without
    // any changed nothing, rather than had nothing recorded.
    void setDamageCollectedHaiku(bool collected) { m_damageCollectedHaiku = collected; }
    bool damageCollectedHaiku() const { return m_damageCollectedHaiku; }
#endif

    void didCreateCompositingRunLoop(WTF::RunLoop&);
    void willDestroyCompositingRunLoop();

#if PLATFORM(WPE) && ENABLE(WPE_PLATFORM) && (USE(GBM) || OS(ANDROID))
    void preferredBufferFormatsDidChange();
#endif

    void visibilityDidChange(bool);
    void backgroundColorDidChange();

#if PLATFORM(HAIKU)
    // Whether a frame of this size can be painted without the swap chain
    // growing past its limit. Compositing thread.
    bool hasRenderTargetFor(const WebCore::IntSize& size) const { return m_swapChain.canProvideTarget(size); }
    // Runs on the compositing thread whenever the UI process gives a buffer back.
    void setRenderTargetReleasedHandler(Function<void()>&& handler) { m_renderTargetReleasedHandler = WTF::move(handler); }
    // Runs on the compositing thread when the UI process wants the page on
    // the screen again in full (DirectPresentHaiku.h): asks for a frame.
    void setRedisplayHandlerHaiku(Function<void()>&& handler) { m_redisplayHandlerHaiku = WTF::move(handler); }
#endif

private:
    AcceleratedSurface(WebPage&, Function<void()>&& frameCompleteHandler, RenderingPurpose);

    RenderingPurpose renderingPurpose() const { return m_renderingPurpose; }
#if PLATFORM(GTK) || ENABLE(WPE_PLATFORM) || PLATFORM(HAIKU)
    bool hardwareAccelerationEnabled() const { return m_hardwareAccelerationEnabled; }
#endif
#if USE(TEXTURE_MAPPER)
    // Only non-composited rendering paints with Skia; the TextureMapper compositor draws with GL.
    bool useSkia() const { return m_useSkia; }
#else
    bool useSkia() const { return true; }
#endif
    bool isOpaque() const;
    std::optional<WebCore::Color> backgroundColor();

#if PLATFORM(GTK) || ENABLE(WPE_PLATFORM) || PLATFORM(HAIKU)
    // IPC::MessageReceiver.
    void didReceiveMessage(IPC::Connection&, IPC::Decoder&) override;

    void releaseBuffer(RendererBufferIdentifier, WTF::UnixFileDescriptor&&);
#endif
#if PLATFORM(HAIKU)
    void setDirectPresentTarget(int32_t area);
    void redisplayDirect();
    void scheduleLastFrameThroughAppServerHaiku(Seconds);
    // A frame presented with a deferred copy (DirectPresenterHaiku) is
    // reported to the UI process (DirectFrame, and so FrameDone) once the
    // copy has reached the screen, as a swap with vertical sync would be.
    bool deferDirectFrameHaiku(RendererBufferIdentifier targetID, uint64_t sequence);
    void directCopyCompletedHaiku();
    void sendDeferredDirectFrameHaiku();
#endif
    void frameDone();
    void releaseUnusedBuffersTimerFired();

#if USE(WPE_RENDERER)
    bool isLegacyWPERenderer() const { return m_swapChain.type() == SwapChain::Type::WPEBackend; }
#endif

    class SwapChainDamageTracker;

    class RenderTarget {
        WTF_MAKE_TZONE_ALLOCATED(RenderTarget);
    public:
        virtual ~RenderTarget();

        RendererBufferIdentifier id() const { return m_id; }

        virtual void willRenderFrame() { }
        virtual void didRenderFrame() { }
        virtual void sendFrame(Vector<WebCore::IntRect, 1>&&) { };

        virtual void sync(bool) { }
        virtual void setReleaseFenceFD(UnixFileDescriptor&&) { }
#if PLATFORM(HAIKU)
        // What changed in this target since it was last current: all a target
        // read back into shared memory needs to copy (nullopt: everything).
        virtual void setReadbackDamage(std::optional<WebCore::Damage>&&) { }
        // Every frame drawn, into any target, with what it changed (nullopt:
        // nothing; collected false: not known).
        virtual void noteFrameDamageHaiku(const std::optional<WebCore::Damage>&, bool /* collected */) { }
#endif
#if PLATFORM(HAIKU)
        // Copies the frame straight into the screen when the UI process has
        // given it a place there; true if it went, and then nothing is read back.
        virtual bool presentDirectlyHaiku(DirectPresenterHaiku*, const std::optional<WebCore::Damage>&) { return false; }
        // False until a frame has been drawn into the target. Until then its
        // pixels are zero, which the screen shows as black.
        bool hasContentsHaiku() const { return m_hasContentsHaiku; }
        void setHasContentsHaiku() { m_hasContentsHaiku = true; }
#endif

        SkSurface* skiaSurface() const { return m_skiaSurface.get(); }

    private:
        // The damage record is maintained by SwapChainDamageTracker alone, which is what keeps it meaning
        // everything that changed since this target was last current.
        friend class SwapChainDamageTracker;

        void setDamage(std::optional<WebCore::Damage>&& damage) { m_damage = WTF::move(damage); }
        const std::optional<WebCore::Damage>& damage() LIFETIME_BOUND { return m_damage; }
        void addDamage(const WebCore::Damage& damage)
        {
            if (m_damage)
                m_damage->add(damage);
        }

        std::optional<WebCore::Damage> m_damage;

    protected:
        RenderTarget(AcceleratedSurface&, const WebCore::IntSize&);

        void createSkiaSurfaceForFramebuffer(unsigned);

        RendererBufferIdentifier m_id;
        const CheckedRef<AcceleratedSurface> m_surface;
        WebCore::IntSize m_size;
        sk_sp<SkSurface> m_skiaSurface;
#if PLATFORM(HAIKU)
        RefPtr<WebCore::GLContextState> m_contextState;
        bool m_hasContentsHaiku { false };
#endif
#if USE(SUMMIT)
    public:
        // The target has been presented since the swap chain made it.
        bool wasPresentedSummit() const { return m_wasPresentedSummit; }
        void setWasPresentedSummit() { m_wasPresentedSummit = true; }
    private:
        bool m_wasPresentedSummit { false };
#endif
    };

#if PLATFORM(GTK) || ENABLE(WPE_PLATFORM) || PLATFORM(HAIKU)
    class RenderTargetShareableBuffer : public RenderTarget {
        WTF_MAKE_TZONE_ALLOCATED(RenderTargetShareableBuffer);
    public:
        virtual ~RenderTargetShareableBuffer();

    private:
        std::unique_ptr<WebCore::GLFence> createRenderingFence(bool) const;

    protected:
        RenderTargetShareableBuffer(AcceleratedSurface&, const WebCore::IntSize&);

        void willRenderFrame() override;
        void sendFrame(Vector<WebCore::IntRect, 1>&&) override;

        virtual bool supportsExplicitSync() const = 0;
        void sync(bool) override;
        void setReleaseFenceFD(UnixFileDescriptor&&) override;

        void initializeColorBuffer(EGLImage = nullptr);

        unsigned m_fbo { 0 };
        unsigned m_depthStencilBuffer { 0 };
        unsigned m_colorBuffer { 0 };
        UnixFileDescriptor m_renderingFenceFD;
        UnixFileDescriptor m_releaseFenceFD;
    };

#if USE(GBM) || OS(ANDROID)
    struct BufferFormat {
        BufferFormat() = default;
        BufferFormat(const BufferFormat&) = delete;
        BufferFormat& operator=(const BufferFormat&) = delete;
        BufferFormat(BufferFormat&& other)
        {
            *this = WTF::move(other);
        }
        BufferFormat& operator=(BufferFormat&& other)
        {
            usage = std::exchange(other.usage, RendererBufferFormat::Usage::Rendering);
            fourcc = std::exchange(other.fourcc, 0);
#if USE(GBM)
            modifiers = WTF::move(other.modifiers);
            gbmDevice = WTF::move(other.gbmDevice);
#endif
            return *this;
        }

        bool operator==(const BufferFormat& other) const
        {
            return usage == other.usage
#if USE(GBM)
                && gbmDevice == other.gbmDevice
                && drmDevice == other.drmDevice
                && modifiers == other.modifiers
#endif
                && fourcc == other.fourcc;
        }

        RendererBufferFormat::Usage usage { RendererBufferFormat::Usage::Rendering };
        uint32_t fourcc { 0 };

#if USE(GBM)
        WebCore::DRMDevice drmDevice;
        Vector<uint64_t, 1> modifiers;
        RefPtr<WebCore::GBMDevice> gbmDevice;
#endif
    };

    class RenderTargetEGLImage final : public RenderTargetShareableBuffer {
    public:
        static std::unique_ptr<RenderTarget> create(AcceleratedSurface&, const WebCore::IntSize&, const BufferFormat&);
#if USE(GBM)
        RenderTargetEGLImage(AcceleratedSurface&, const WebCore::IntSize&, EGLImage, WebCore::DMABufBufferAttributes&&, RendererBufferFormat::Usage);
#endif
#if OS(ANDROID)
        RenderTargetEGLImage(AcceleratedSurface&, const WebCore::IntSize&, EGLImage, RefPtr<AHardwareBuffer>&&);
#endif
        ~RenderTargetEGLImage();

    private:
        bool supportsExplicitSync() const override { return true; }

        EGLImage m_image { nullptr };
    };
#endif // USE(GBM) || OS(ANDROID)

    class RenderTargetSHMImage final : public RenderTargetShareableBuffer {
    public:
        static std::unique_ptr<RenderTarget> create(AcceleratedSurface&, const WebCore::IntSize&);
        RenderTargetSHMImage(AcceleratedSurface&, const WebCore::IntSize&, Ref<WebCore::ShareableBitmap>&&, WebCore::ShareableBitmapHandle&&);
#if PLATFORM(HAIKU)
        // A buffer of the GPU's that the UI process maps (SharedTargetHaiku).
        struct SharedTargetHaiku {
            void* handle { nullptr };
            int32_t area { -1 };
            uint32_t offset { 0 };
            uint32_t bytesPerRow { 0 };
        };
        RenderTargetSHMImage(AcceleratedSurface&, const WebCore::IntSize&, SharedTargetHaiku&&);
#endif
        ~RenderTargetSHMImage();

    private:
        bool supportsExplicitSync() const override { return false; }
        void didRenderFrame() override;
#if PLATFORM(HAIKU)
        bool readBackThroughPixelBuffer();
        bool copyIntoSharedTargetHaiku();
        // The frame's memory is a GPU buffer the frames are blitted into,
        // instead of m_bitmap they are read back into.
        std::optional<SharedTargetHaiku> m_sharedTargetHaiku;
        bool presentDirectlyHaiku(DirectPresenterHaiku*, const std::optional<WebCore::Damage>&) override;
        void sendFrame(Vector<WebCore::IntRect, 1>&&) override;
        unsigned m_pixelBuffer { 0 };
        // The last frame went into the screen, not into m_bitmap.
        bool m_presentedDirectly { false };
        // Its deferred copy (0: copied before the present returned).
        uint64_t m_directSequenceHaiku { 0 };
        // m_bitmap is older than what was presented since: read it all next time.
        bool m_bitmapStale { false };
        void setReadbackDamage(std::optional<WebCore::Damage>&& damage) override { m_readbackDamage = WTF::move(damage); }
        void noteFrameDamageHaiku(const std::optional<WebCore::Damage>&, bool collected) override;
        std::optional<WebCore::Damage> m_readbackDamage;
        // What changed in the page since m_bitmap was last read, by frames in
        // any target, presented directly or not (nullopt: not known). Frames
        // into the screen leave m_bitmap behind; this is all it has missed.
        std::optional<WebCore::Damage> m_bitmapDamageHaiku;
#endif

        // Null with a shared target (Haiku).
        const RefPtr<WebCore::ShareableBitmap> m_bitmap;
    };

    // Exports the framebuffer as a DMA-BUF, so it stays with the platforms that
    // have one; Haiku uses RenderTargetSHMImage above.
#if PLATFORM(GTK) || ENABLE(WPE_PLATFORM)
    class RenderTargetTexture final : public RenderTargetShareableBuffer {
    public:
        static std::unique_ptr<RenderTarget> create(AcceleratedSurface&, const WebCore::IntSize&);
        RenderTargetTexture(AcceleratedSurface&, const WebCore::IntSize&, Ref<WebCore::BitmapTexture>&&, uint32_t format, Vector<WTF::UnixFileDescriptor>&&, Vector<uint32_t>&& offsets, Vector<uint32_t>&& strides, uint64_t modifier);
        ~RenderTargetTexture();

    private:
        bool supportsExplicitSync() const override { return true; }

        const Ref<WebCore::BitmapTexture> m_texture;
    };
#endif
#endif // PLATFORM(GTK) || ENABLE(WPE_PLATFORM) || PLATFORM(HAIKU)

#if USE(WPE_RENDERER)
    class RenderTargetWPEBackend final : public RenderTarget {
    public:
        static std::unique_ptr<RenderTarget> create(AcceleratedSurface&, const WebCore::IntSize&, UnixFileDescriptor&&);
        RenderTargetWPEBackend(AcceleratedSurface&, const WebCore::IntSize&, UnixFileDescriptor&&);
        ~RenderTargetWPEBackend();

        uint64_t window() const;
        void resize(const WebCore::IntSize&);

    private:
        void willRenderFrame() override;
        void didRenderFrame() override;

        struct wpe_renderer_backend_egl_target* m_backend { nullptr };
    };
#endif

    class SwapChain {
        WTF_MAKE_NONCOPYABLE(SwapChain);
    public:
        explicit SwapChain(AcceleratedSurface&);

        enum class Type {
            Invalid,
#if PLATFORM(GTK) || ENABLE(WPE_PLATFORM) || PLATFORM(HAIKU)
#if USE(GBM) || OS(ANDROID)
            EGLImage,
#endif
            SharedMemory,
            Texture,
#endif
#if USE(WPE_RENDERER)
            WPEBackend
#endif
        };

        Type type() const { return m_type; }
        bool resize(const WebCore::IntSize&);
        bool handleBufferFormatChangeIfNeeded();
        const WebCore::IntSize& size() const LIFETIME_BOUND { return m_size; }
        bool isEmpty() const { return m_freeTargets.isEmpty() && m_lockedTargets.isEmpty(); }
        RenderTarget* nextTarget();
        void releaseTarget(RendererBufferIdentifier, UnixFileDescriptor&& releaseFence);
#if USE(SUMMIT)
        // Gives back the target nextTarget() just handed out, unpresented, to be handed out next.
        void returnUnpresentedTargetSummit(RenderTarget&);
#endif
#if PLATFORM(HAIKU)
        // A new size resets the chain; otherwise a target is free or may still be made.
        bool canProvideTarget(const WebCore::IntSize& size) const { return size != m_size || !m_freeTargets.isEmpty() || m_lockedTargets.size() < s_maximumBuffers; }
#endif
        void reset();
        void releaseUnusedBuffers();

        template<typename Functor> void forEachTarget(NOESCAPE const Functor& functor)
        {
            for (auto& target : m_freeTargets)
                functor(*target);
            for (auto& target : m_lockedTargets)
                functor(*target);
        }

#if (PLATFORM(GTK) || ENABLE(WPE_PLATFORM) || PLATFORM(HAIKU)) && (USE(GBM) || OS(ANDROID))
        void setupBufferFormat();
#endif

#if USE(WPE_RENDERER)
        uint64_t window();
#endif

    private:
        // FIXME: Allow configuring the initial buffer count, e.g. for triple buffering.
        static constexpr unsigned s_initialBuffers = 2;
        static constexpr unsigned s_maximumBuffers = 4;

        std::unique_ptr<RenderTarget> createTarget() const;

        const CheckedRef<AcceleratedSurface> m_surface;
        Type m_type { Type::Invalid };
        WebCore::IntSize m_size;
        Vector<std::unique_ptr<RenderTarget>, s_maximumBuffers> m_freeTargets;
        Vector<std::unique_ptr<RenderTarget>, s_maximumBuffers> m_lockedTargets;
        bool m_initialTargetsCreated { false };
#if (PLATFORM(GTK) || ENABLE(WPE_PLATFORM) || PLATFORM(HAIKU)) && (USE(GBM) || OS(ANDROID))
        mutable Lock m_bufferFormatLock;
        BufferFormat m_bufferFormat WTF_GUARDED_BY_LOCK(m_bufferFormatLock);
        bool m_bufferFormatChanged WTF_GUARDED_BY_LOCK(m_bufferFormatLock) { false };
#endif
#if USE(WPE_RENDERER)
        UnixFileDescriptor m_hostFD;
        WebCore::IntSize m_initialSize;
#endif
    };

    class SwapChainDamageTracker {
        WTF_MAKE_NONCOPYABLE(SwapChainDamageTracker);
    public:
        // A record needs individual rects only when a consumer walks them - the platform on the non-GL
        // path, and the Skia compositor when it draws just the damage. Everyone else reads the bounds.
        SwapChainDamageTracker(SwapChain& swapChain, bool platformWalksDamageRects)
            : m_swapChain(swapChain)
            , m_platformWalksDamageRects(platformWalksDamageRects)
        {
        }

        void setRectangleThreshold(unsigned threshold) { m_rectangleThreshold = threshold; }
        void setDamageUsedForCompositing(bool used) { m_damageUsedForCompositing = used; }

        enum class AccumulateIntoSwapChain : bool { No, Yes };

        void recordFrameDamage(WebCore::Damage&&, AccumulateIntoSwapChain);
        const std::optional<WebCore::Damage>& frameDamage() const LIFETIME_BOUND { return m_frameDamage; }
        Vector<WebCore::IntRect, 1> takeFrameDamageRects();

        void didPresent(RenderTarget&, TargetContents);
        const std::optional<WebCore::Damage>& damageSinceTargetWasLastCurrent(RenderTarget& target LIFETIME_BOUND) { return target.damage(); }

        // Discards the pending frame damage and every target's record, e.g. when the swap chain is
        // resized, which leaves the targets holding contents no record can describe.
        void reset()
        {
            m_frameDamage = std::nullopt;
            m_swapChain.forEachTarget([](RenderTarget& target) {
                target.setDamage(std::nullopt);
            });
        }

    private:
        bool needsFineGrainedDamage() const { return m_platformWalksDamageRects || m_damageUsedForCompositing; }

        SwapChain& m_swapChain;
        const bool m_platformWalksDamageRects;
        std::atomic<bool> m_damageUsedForCompositing { false };
        std::optional<WebCore::Damage> m_frameDamage;
        // The most rects takeFrameDamageRects() will return. Once the frame damage holds more than
        // this many rects, they all collapse into their single bounding box, trading precision for a
        // smaller message to the platform. Only takeFrameDamageRects() is affected, so the per-target
        // damage used for compositing stays fine-grained no matter how many rects the frame has.
        unsigned m_rectangleThreshold { 4 };
    };

    const WeakRef<WebPage> m_webPage;
    Function<void()> m_frameCompleteHandler;
#if PLATFORM(HAIKU)
    Function<void()> m_renderTargetReleasedHandler;
    Function<void()> m_redisplayHandlerHaiku;
    std::unique_ptr<DirectPresenterHaiku> m_directPresenter;
    bool m_forceFrameThroughAppServerHaiku { false };
    // Frames presented directly since one last went through app_server, and
    // when that was (didRenderFrame()).
    bool m_directPagesPendingHaiku { false };
    // When the screen first got a frame app_server's copy does not have.
    MonotonicTime m_directPagesPendingSinceHaiku;
    MonotonicTime m_lastFrameThroughAppServerHaiku;
    // The last frame presented directly that changed something.
    MonotonicTime m_lastChangedDirectFrameHaiku;
    // scheduleLastFrameThroughAppServerHaiku() found the page quiet and asked
    // for the frame that goes through app_server.
    bool m_lastFrameThroughAppServerRequestedHaiku { false };
    // What frames presented directly have changed since one last went
    // through app_server, which that one draws there (didRenderFrame()).
    WebCore::Region m_directDamageHaiku;
    // A DirectFrame held until its deferred copy is done (deferDirectFrameHaiku()).
    std::optional<RendererBufferIdentifier> m_deferredDirectFrameHaiku;
    uint64_t m_deferredDirectSequenceHaiku { 0 };
    bool m_damageCollectedHaiku { false };
#endif
#if USE(TEXTURE_MAPPER)
    bool m_useSkia { false };
#endif
    uint64_t m_id { 0 };
    RenderingPurpose m_renderingPurpose { RenderingPurpose::Composited };
#if PLATFORM(GTK) || ENABLE(WPE_PLATFORM) || PLATFORM(HAIKU)
    bool m_hardwareAccelerationEnabled { true };
#endif
    mutable Lock m_backgroundColorLock;
    std::optional<WebCore::Color> m_backgroundColor WTF_GUARDED_BY_LOCK(m_backgroundColorLock);
    SwapChain m_swapChain;
    RenderTarget* m_target { nullptr };
    Vector<std::pair<RenderTarget*, Vector<WebCore::IntRect, 1>>, 1> m_pendingFrameNotifyTargets;
    bool m_isVisible { false };
    bool m_useExplicitSync { false };
    std::unique_ptr<RunLoop::Timer> m_releaseUnusedBuffersTimer;
    RefPtr<WTF::RunLoop> m_compositingRunLoop;
    SwapChainDamageTracker m_damageTracker;
};

} // namespace WebKit

#endif // USE(COORDINATED_GRAPHICS)
