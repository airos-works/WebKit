include(platform/Haiku.cmake)
include(platform/ImageDecoders.cmake)
include(platform/OpenSSL.cmake)

if (ENABLE_PDFJS)
    include(${THIRDPARTY_DIR}/pdfjs/PdfJSFiles.cmake)
    set(HaikuPDFJSExtras ${WEBCORE_DIR}/Modules/pdfjs-extras/haiku)
    set(HaikuPDFJSResources ${WebCore_DERIVED_SOURCES_DIR}/PDFJSResourcesHaiku.cpp)
    add_custom_command(OUTPUT ${HaikuPDFJSResources}
        COMMAND ${PYTHON_EXECUTABLE} ${TOOLS_DIR}/Scripts/generate-pdfjs-haiku-resources.py
            --pdfjs ${THIRDPARTY_DIR}/pdfjs --extras ${HaikuPDFJSExtras} --output ${HaikuPDFJSResources}
        DEPENDS ${TOOLS_DIR}/Scripts/generate-pdfjs-haiku-resources.py ${PdfJSFiles}
            ${THIRDPARTY_DIR}/pdfjs/PdfJSFiles.cmake
            ${HaikuPDFJSExtras}/configuration.js ${HaikuPDFJSExtras}/content-script.js ${HaikuPDFJSExtras}/style.css
        VERBATIM)
    list(APPEND WebCore_SOURCES loader/haiku/ResourceLoaderHaiku.cpp ${HaikuPDFJSResources})
    list(APPEND WebCore_PRIVATE_INCLUDE_DIRECTORIES ${WEBCORE_DIR}/loader/haiku)
endif ()

# The site quirk table (page/QuirkTable.json), compiled in: Haiku has no resource bundle to load it from.
set(HaikuQuirkTable ${WebCore_DERIVED_SOURCES_DIR}/QuirkTableHaiku.cpp)
add_custom_command(OUTPUT ${HaikuQuirkTable}
    COMMAND ${PYTHON_EXECUTABLE} ${TOOLS_DIR}/Scripts/generate-quirk-table-haiku.py
        --input ${WEBCORE_DIR}/page/QuirkTable.json --output ${HaikuQuirkTable}
    DEPENDS ${TOOLS_DIR}/Scripts/generate-quirk-table-haiku.py ${WEBCORE_DIR}/page/QuirkTable.json
    VERBATIM)
list(APPEND WebCore_SOURCES ${HaikuQuirkTable})

find_package(SQLite3 REQUIRED)
if (NOT TARGET SQLite3::SQLite3) # CMake < 4.3
    add_library(SQLite3::SQLite3 ALIAS SQLite::SQLite3)
endif ()

# Enable all GNU and BSD extensions
add_definitions(-D_DEFAULT_SOURCE)

if(USE_CURL)
  include(platform/Curl.cmake)
  list(APPEND WebCore_SOURCES
    platform/network/haiku/CookieStorageSessionHaikuCurl.cpp
    platform/network/haiku/CurlSSLHandleHaiku.cpp
    platform/network/curl/CurlCacheEntry.cpp
    platform/network/curl/CurlCacheManager.cpp
  )
else()
  list(APPEND WebCore_INCLUDE_DIRECTORIES
    "${WEBCORE_DIR}/platform/network/haiku"
  )

  list(APPEND WebCore_SOURCES
    platform/network/haiku/BUrlProtocolHandler.cpp
    platform/network/haiku/CertificateInfo.cpp
    platform/network/haiku/CookieJarHaiku.cpp
    platform/network/haiku/DNSHaiku.cpp
    platform/network/haiku/HaikuFormDataStream.cpp
    platform/network/haiku/ResourceHandleHaiku.cpp
    platform/network/haiku/ResourceRequestHaiku.cpp

    platform/network/haiku/CredentialStorageHaiku.cpp
    platform/network/haiku/NetworkStorageSessionHaiku.cpp
  )

  list(APPEND WebCore_LIBRARIES netservices shared)
  list(APPEND WebCore_PRIVATE_FRAMEWORK_HEADERS
    platform/network/haiku/AuthenticationChallenge.h
    platform/network/haiku/CertificateInfo.h
    platform/network/haiku/HaikuFormDataStream.h
    platform/network/haiku/ResourceError.h
    platform/network/haiku/ResourceRequest.h
    platform/network/haiku/ResourceResponse.h
  )

endif()

list(APPEND WebCore_PRIVATE_FRAMEWORK_HEADERS
    platform/haiku/RenderingStallHaiku.h
)

list(APPEND WebCore_PRIVATE_INCLUDE_DIRECTORIES
    ${WEBCORE_DIR}/platform/video-codecs
    /system/develop/headers/private/netservices
)

if (ENABLE_WEB_AUTHN)
  # The FIDO response converter needs these DER helpers. They are plain C++
  # despite living beside the Cocoa crypto implementation, and nothing else in
  # that directory is built here.
  list(APPEND WebCore_INCLUDE_DIRECTORIES
    "${WEBCORE_DIR}/crypto/cocoa"
  )
  list(APPEND WebCore_SOURCES
    crypto/cocoa/CommonCryptoDERUtilities.cpp
    # Listed only for CMake+Cocoa upstream; both are portable C++ and hold the
    # extension-output conversions the JS bindings call.
    Modules/webauthn/AuthenticationExtensionsClientInputs.cpp
    Modules/webauthn/AuthenticationExtensionsClientOutputs.cpp
  )
endif ()

list(APPEND WebCore_INCLUDE_DIRECTORIES
  "${THIRDPARTY_DIR}/ANGLE/"
  "${THIRDPARTY_DIR}/ANGLE/include/KHR"
  "${WEBCORE_DIR}/page/scrolling/coordinatedgraphics"
  "${WEBCORE_DIR}/platform/glib"
  "${WEBCORE_DIR}/platform/haiku"
  "${WEBCORE_DIR}/platform/graphics/egl"
  "${WEBCORE_DIR}/platform/graphics/opengl"
  "${WEBCORE_DIR}/platform/graphics/opentype"
  "${WEBCORE_DIR}/platform/graphics/texmap/coordinated"
  "${WEBCORE_DIR}/platform/mediacapabilities"
  "${FORWARDING_HEADERS_DIR}/JavaScriptCore"
  "${CMAKE_SOURCE_DIR}/Source"
)

list(APPEND WebCore_SOURCES
  accessibility/playstation/AXObjectCachePlayStation.cpp
  accessibility/playstation/AccessibilityObjectPlayStation.cpp

  bindings/js/CachedScriptSourceProviderHaiku.cpp

  editing/glib/EditorGLib.cpp

  page/haiku/DragControllerHaiku.cpp
  page/haiku/EventHandlerHaiku.cpp
  page/haiku/ResourceUsageThreadHaiku.cpp
  page/linux/ResourceUsageOverlayLinux.cpp

  page/PointerLockController.cpp

  platform/Cursor.cpp

  platform/haiku/CursorHaiku.cpp
  platform/haiku/DragImageHaiku.cpp
  platform/haiku/DragDataHaiku.cpp
  platform/haiku/ErrorsHaiku.cpp
  platform/haiku/FileSystemHaiku.cpp
  platform/haiku/KeyedDecoderHaiku.cpp
  platform/haiku/KeyedEncoderHaiku.cpp
  platform/haiku/KURLHaiku.cpp
  platform/haiku/LoggingHaiku.cpp
  platform/haiku/MIMETypeRegistryHaiku.cpp
  platform/haiku/MainThreadSharedTimerHaiku.cpp
  platform/haiku/PasteboardHaiku.cpp
  platform/haiku/PlatformKeyboardEventHaiku.cpp
  platform/haiku/PlatformMouseEventHaiku.cpp
  platform/haiku/PlatformScreenHaiku.cpp
  platform/haiku/PlatformSpeechSynthesizerHaiku.cpp
  platform/haiku/PopupMenuHaiku.cpp
  platform/haiku/SearchPopupMenuHaiku.cpp
  platform/haiku/SharedMemoryHaiku.cpp
  platform/haiku/SharedTimerHaiku.cpp
  platform/haiku/SoundHaiku.cpp
  platform/haiku/TemporaryLinkStubs.cpp
  platform/haiku/UserAgentHaiku.cpp
  platform/haiku/WidgetHaiku.cpp


  platform/graphics/PlatformDisplay.cpp
  platform/graphics/WOFFFileFormat.cpp

  platform/graphics/haiku/AffineTransformHaiku.cpp
  platform/graphics/haiku/ColorHaiku.cpp
  platform/graphics/haiku/SystemFontDatabaseHaiku.cpp
  platform/graphics/haiku/FloatPointHaiku.cpp
  platform/graphics/haiku/FloatRectHaiku.cpp
  platform/graphics/haiku/FloatSizeHaiku.cpp
  platform/graphics/haiku/IntPointHaiku.cpp
  platform/graphics/haiku/IntRectHaiku.cpp
  platform/graphics/haiku/IntSizeHaiku.cpp
  platform/graphics/haiku/IconHaiku.cpp
  platform/graphics/haiku/DashManifestHaiku.cpp
  platform/graphics/haiku/DashPlaybackHaiku.cpp
  platform/graphics/haiku/DashResourceLoaderHaiku.cpp
  platform/graphics/haiku/HLSPlaylistHaiku.cpp
  platform/graphics/haiku/FragmentedMP4ParserHaiku.cpp
  platform/graphics/haiku/MPEGAudioParserHaiku.cpp
  platform/graphics/haiku/CDMProxyHaiku.cpp
  platform/graphics/haiku/CencCryptoHaiku.cpp
  platform/graphics/haiku/MediaDecoderSelectionHaiku.cpp
  platform/graphics/haiku/MediaTrackSeekHaiku.cpp
  platform/graphics/haiku/MediaPlayerPrivateHaiku.cpp
  platform/graphics/haiku/MediaPlayerPrivateHaikuMSE.cpp
  platform/graphics/haiku/PlatformMediaEngineConfigurationFactoryHaiku.cpp
)

if (USE_SKIA)
  # Skia brings its own graphics context, fonts, paths, gradients, images and
  # image buffers; see platform/SourcesSkia.txt. Only the Haiku pieces it has no
  # equivalent for stay above.
  include(platform/Skia.cmake)
  list(APPEND WebCore_SOURCES platform/skia/DragImageSkia.cpp)
  # The Haiku themes draw with BControlLook, which needs a BView to draw into.
  # Adwaita is the theme the other Skia ports use and paints through
  # GraphicsContext alone, so it works whatever is behind the context.
  include(platform/Adwaita.cmake)
  # Adwaita's form controls draw Haiku's (BControlLook) where they can (#114).
  list(APPEND WebCore_SOURCES platform/graphics/haiku/ControlLookHaiku.cpp)
else ()
  list(APPEND WebCore_SOURCES
  platform/graphics/haiku/BitmapImageHaiku.cpp
  platform/graphics/haiku/ComplexTextControllerHaiku.cpp
  platform/graphics/haiku/FontCacheHaiku.cpp
  platform/graphics/haiku/FontCustomPlatformData.cpp
  platform/graphics/opentype/OpenTypeUtilities.cpp
  platform/graphics/haiku/FontDescriptionHaiku.cpp
  platform/graphics/haiku/FontPlatformDataHaiku.cpp
  platform/graphics/haiku/FontHaiku.cpp
  platform/graphics/haiku/GlyphPageTreeNodeHaiku.cpp
  platform/graphics/haiku/GradientHaiku.cpp
  platform/graphics/haiku/GraphicsContextHaiku.cpp
  platform/graphics/haiku/ImageBufferHaiku.cpp
  platform/graphics/haiku/ImageHaiku.cpp
  platform/graphics/haiku/NativeImageHaiku.cpp
  platform/graphics/haiku/PathHaiku.cpp
  platform/graphics/haiku/ShareableBitmapHaiku.cpp
  platform/graphics/haiku/SimpleFontDataHaiku.cpp
  platform/graphics/haiku/TileHaiku.cpp
  platform/graphics/haiku/TiledBackingStoreHaiku.cpp

  platform/haiku/ScrollbarThemeHaiku.cpp
  platform/haiku/ThemeHaiku.cpp
  rendering/haiku/RenderThemeHaiku.cpp

  platform/image-decoders/haiku/ImageDecoderHaiku.cpp
  )
endif ()

# WebGPU on Dawn (#158): the backend (an implementation of the WebGPU C++ API,
# Source/WebGPU/WebGPUCpp.h) is the only code that includes Dawn's headers, so
# only its files get Dawn's include directory.
if (USE_DAWN)
    set(WebCore_DAWN_SOURCES
        Modules/WebGPU/Dawn/DawnAdapter.cpp
        Modules/WebGPU/Dawn/DawnBuffer.cpp
        Modules/WebGPU/Dawn/DawnCommandEncoder.cpp
        Modules/WebGPU/Dawn/DawnConversions.cpp
        Modules/WebGPU/Dawn/DawnDevice.cpp
        Modules/WebGPU/Dawn/DawnInstance.cpp
        Modules/WebGPU/Dawn/DawnObjects.cpp
        Modules/WebGPU/Dawn/DawnPassEncoders.cpp
        Modules/WebGPU/Dawn/DawnPresentationContext.cpp
        Modules/WebGPU/Dawn/DawnQueue.cpp
        Modules/WebGPU/Dawn/DawnRenderBundleEncoder.cpp
        Modules/WebGPU/Dawn/DawnTexture.cpp
        Modules/WebGPU/Dawn/WebGPUCompositorIntegrationDawn.cpp
        Modules/WebGPU/Dawn/WebGPUIntegrationDawn.cpp
    )
    list(APPEND WebCore_SOURCES ${WebCore_DAWN_SOURCES} html/canvas/GPUCanvasContextDawn.cpp)
    set_source_files_properties(${WebCore_DAWN_SOURCES} PROPERTIES INCLUDE_DIRECTORIES "${Dawn_INCLUDE_DIR}")
    list(APPEND WebCore_LIBRARIES Dawn::webgpu_dawn)
endif ()

list(APPEND WebCore_SOURCES
  platform/haiku/RenderingStallHaiku.cpp

  platform/network/haiku/NetworkStateNotifierHaiku.cpp

  platform/mock/GeolocationClientMock.cpp

  platform/text/Hyphenation.cpp
  platform/text/LocaleICU.cpp

  platform/text/haiku/StringHaiku.cpp

  platform/unix/LoggingUnix.cpp
  platform/unix/SharedMemoryUnix.cpp


  inspector/LegacyWebSocketInspectorInstrumentation.cpp
)

if (ENABLE_WEB_AUDIO)
    list(APPEND WebCore_SOURCES
        platform/audio/haiku/AudioBusHaiku.cpp
        platform/audio/haiku/AudioDestinationHaiku.cpp
        platform/audio/haiku/AudioFileReaderHaiku.cpp
    )
endif ()

# PannerNode's HRTF impulse responses, built into the library (AudioBusHaiku.cpp).
if (ENABLE_WEB_AUDIO)
    set(HAIKU_HRTF_HEADER "${WebCore_DERIVED_SOURCES_DIR}/HaikuHRTFComposite.h")
    set(HAIKU_HRTF_WAV "${WEBCORE_DIR}/platform/audio/resources/Composite.wav")
    if (NOT EXISTS "${HAIKU_HRTF_HEADER}" OR "${HAIKU_HRTF_WAV}" IS_NEWER_THAN "${HAIKU_HRTF_HEADER}")
        file(READ "${HAIKU_HRTF_WAV}" _haiku_hrtf HEX)
        string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _haiku_hrtf "${_haiku_hrtf}")
        file(WRITE "${HAIKU_HRTF_HEADER}" "static const unsigned char hrtfCompositeWav[] = {${_haiku_hrtf}};\n")
    endif ()
endif ()

# Web Audio's FFTs (analysers, convolution, HRTF panning, periodic waves) use
# PFFFT from the libwebrtc tree; without it the stub asserts on every call.
if (ENABLE_WEB_AUDIO AND USE_LIBWEBRTC)
    list(APPEND WebCore_SOURCES platform/audio/haiku/FFTFrameHaiku.cpp)
else ()
    list(APPEND WebCore_SOURCES platform/audio/FFTFrameStub.cpp)
endif ()

list(APPEND WebCore_PRIVATE_INCLUDE_DIRECTORIES
    "${WEBCORE_DIR}/platform/audio/haiku"
)

if (ENABLE_VIDEO)
    list(APPEND WebCore_SOURCES
        platform/graphics/haiku/VideoFrameHaiku.cpp
    )
endif ()

# Camera, microphone and screen capture through the Media Kit and app_server,
# and the player for MediaStreams.
if (ENABLE_MEDIA_STREAM)
    list(APPEND WebCore_SOURCES
        platform/graphics/haiku/MediaPlayerPrivateMediaStreamHaiku.cpp
        platform/mediastream/haiku/AudioMediaStreamTrackRendererHaiku.cpp
        platform/mediastream/haiku/HaikuCaptureNode.cpp
        platform/mediastream/haiku/HaikuCaptureSources.cpp
        platform/mediastream/haiku/MediaStreamTrackAudioSourceProviderHaiku.cpp
        platform/mediastream/haiku/MockRealtimeSourcesHaiku.cpp
    )
    list(APPEND WebCore_PRIVATE_INCLUDE_DIRECTORIES
        "${WEBCORE_DIR}/platform/mediastream/haiku"
    )
    # WebProcess frees the devices in use before it exits.
    list(APPEND WebCore_PRIVATE_FRAMEWORK_HEADERS
        platform/mediastream/haiku/HaikuCaptureNode.h
    )

    # SpeechRecognition (Summit #159): the microphone's audio goes to the
    # system's speech recogniser, BSpeechRecognizer of the Neural Kit
    # (libneural.so), which air/OS has and stock Haiku does not. The engine
    # does not link the kit: it opens libsummitspeech.so at first use
    # (Modules/speech/haiku/SpeechRecognitionShimHaiku.h), and without it
    # SpeechRecognition.start() fails with service-not-allowed.
    list(APPEND WebCore_SOURCES
        Modules/speech/haiku/SpeechRecognitionTaskHaiku.cpp
        Modules/speech/haiku/SpeechRecognizerHaiku.cpp
    )
    list(APPEND WebCore_PRIVATE_INCLUDE_DIRECTORIES
        "${WEBCORE_DIR}/Modules/speech/haiku"
    )

    # libsummitspeech.so itself, where the SDK has the recogniser (a sysroot
    # of an air/OS with it; HAIKU_NEURAL_INCLUDE_DIR and HAIKU_NEURAL_LIBRARY
    # name the kit's headers/os directory and libneural.so elsewhere). It
    # goes beside libWebKit.so in the package. The engine builds, and runs,
    # without it.
    find_path(HAIKU_NEURAL_INCLUDE_DIR neural/SpeechRecognizer.h PATH_SUFFIXES os)
    find_library(HAIKU_NEURAL_LIBRARY neural)
    if (HAIKU_NEURAL_INCLUDE_DIR AND HAIKU_NEURAL_LIBRARY)
        message(STATUS "Speech recognition: libsummitspeech.so with ${HAIKU_NEURAL_LIBRARY}")
        # A shared library, so that it is linked as the engine's others are
        # (CMAKE_SHARED_LINKER_FLAGS: the SDK's unwinder specs and library
        # paths); nothing links it, the engine opens it.
        add_library(summitspeech SHARED ${WEBCORE_DIR}/Modules/speech/haiku/SpeechRecognitionShimHaiku.cpp)
        # The kit's headers first: a sysroot older than the recogniser has
        # the kit's other headers, without the recogniser's messages.
        target_include_directories(summitspeech BEFORE PRIVATE "${HAIKU_NEURAL_INCLUDE_DIR}")
        target_compile_options(summitspeech PRIVATE -Wno-multichar -fvisibility=hidden)
        target_link_libraries(summitspeech PRIVATE ${HAIKU_NEURAL_LIBRARY} be)
        set_target_properties(summitspeech PROPERTIES
            PREFIX "lib"
            SUFFIX ".so"
            LIBRARY_OUTPUT_DIRECTORY "${CMAKE_LIBRARY_OUTPUT_DIRECTORY}"
            # libneural.so is the system's, on the default library path.
            SKIP_BUILD_RPATH ON
        )
        add_dependencies(WebCore summitspeech)
    else ()
        message(STATUS "Speech recognition: no neural/SpeechRecognizer.h or libneural.so in the SDK; libsummitspeech.so is not built")
    endif ()
endif ()

# TS demuxing uses version-checked public FFmpeg APIs at runtime. Keep the
# dependency's headers local to this source, without rebuilding every PCH user.
if (ENABLE_MEDIA_SOURCE)
    find_path(HaikuFFmpeg_INCLUDE_DIR libavformat/avformat.h
        HINTS /boot/home/summit-deps/ffmpeg-6.1.2-headers/include REQUIRED)
    list(APPEND WebCore_SOURCES platform/graphics/haiku/MPEGTSParserHaiku.cpp)
    set_source_files_properties(platform/graphics/haiku/MPEGTSParserHaiku.cpp PROPERTIES
        INCLUDE_DIRECTORIES "${HaikuFFmpeg_INCLUDE_DIR}"
        SKIP_PRECOMPILE_HEADERS ON)
endif ()

# WebRTC through libwebrtc (Source/ThirdParty/libwebrtc, built for Haiku by
# its CMakeLists.txt), with libyuv for picture conversions, and libvpx, Opus
# and libwebm from the same tree for MediaRecorder.
if (USE_LIBWEBRTC)
    list(APPEND WebCore_SOURCES
        platform/graphics/haiku/WebMParserHaiku.cpp
        platform/mediastream/haiku/HaikuVoiceProcessing.cpp
        platform/mediastream/libwebrtc/haiku/LibWebRTCH264DecoderHaiku.cpp
        platform/mediastream/libwebrtc/haiku/LibWebRTCHaiku.cpp
        platform/mediastream/libwebrtc/haiku/WebCodecsHaiku.cpp
        platform/audio/haiku/WebCodecsAudioHaiku.cpp
    )
    if (ENABLE_MEDIA_RECORDER)
        list(APPEND WebCore_SOURCES
            platform/mediarecorder/MediaRecorderPrivateHaiku.cpp
        )
    endif ()
    list(APPEND WebCore_PRIVATE_INCLUDE_DIRECTORIES
        "${WEBCORE_DIR}/platform/mediastream/libwebrtc/haiku"
    )
    list(APPEND WebCore_PRIVATE_FRAMEWORK_HEADERS
        platform/mediastream/libwebrtc/haiku/LibWebRTCProviderHaiku.h
    )
    list(APPEND WebCore_SYSTEM_INCLUDE_DIRECTORIES
        "${THIRDPARTY_DIR}/libwebrtc/Source/third_party/libyuv/include"
        "${THIRDPARTY_DIR}/libwebrtc/Source/third_party/libwebm"
        "${THIRDPARTY_DIR}/libwebrtc/Source/third_party/libwebm/webm_parser/include"
        "${THIRDPARTY_DIR}/libwebrtc/Source/third_party/opus/src/include"
        "${THIRDPARTY_DIR}/libwebrtc/Source/third_party/pffft/src"
    )
endif ()

# Adwaita.cmake already lists this one, and listing it twice concatenates the
# stylesheet into the user agent sheet twice.
if (NOT USE_SKIA)
  list(APPEND WebCore_USER_AGENT_STYLE_SHEETS
      ${WebCore_DERIVED_SOURCES_DIR}/ModernMediaControls.css
  )
endif ()

if (WTF_USE_COORDINATED_GRAPHICS)
    list(APPEND WebCore_SOURCES
        platform/graphics/texmap/coordinated/CoordinatedTile.cpp
    )
else()

endif()

set(WebCore_USER_AGENT_SCRIPTS
    ${WebCore_DERIVED_SOURCES_DIR}/ModernMediaControls.js
)

if (NOT USE_SKIA)
  set(WebCore_USER_AGENT_SCRIPTS_DEPENDENCIES ${WEBCORE_DIR}/rendering/haiku/RenderThemeHaiku.cpp)
endif ()

list(APPEND WebCore_LIBRARIES
  be
  #bnetapi
  bsd
  execinfo
  #${LIBGCRYPT_LIBRARIES}
  ${JPEG_LIBRARY}
  network
  ${PNG_LIBRARY}
  psl
  shared
  #${LIBTASN1_LIBRARIES}
  textencoding
  translation
  ${WEBP_LIBRARIES}
  ${LIBXSLT_LIBRARIES}
)

list(APPEND WebCore_SYSTEM_INCLUDE_DIRECTORIES
  ${GNUTLS_INCLUDE_DIRS}
  ${ICU_INCLUDE_DIRS}
  ${LIBXML2_INCLUDE_DIR}
  ${LIBXSLT_INCLUDE_DIR}
  ${SQLITE_INCLUDE_DIR}
  ${WEBP_INCLUDE_DIRS}
  ${ZLIB_INCLUDE_DIRS}
  #/system/develop/headers/private/netservices
)

if (ENABLE_WEB_AUDIO)
    #    list(APPEND WebCore_INCLUDE_DIRECTORIES
    #    "${WEBCORE_DIR}/platform/graphics/gstreamer"
    #)

    list(APPEND WebCore_LIBRARIES
        media
    )
endif ()

if (ENABLE_VIDEO)
    list(APPEND WebCore_LIBRARIES
        media
    )
endif ()

if (WTF_USE_3D_GRAPHICS)
    list(APPEND WebCore_INCLUDE_DIRECTORIES
        "${WEBCORE_DIR}/platform/graphics/opengl"
        "${WEBCORE_DIR}/platform/graphics/surfaces"
        "${WEBCORE_DIR}/platform/graphics/surfaces/glx"
        "${WEBCORE_DIR}/platform/graphics/texmap"
    )

    if (WTF_USE_EGL)
        list(APPEND WebCore_INCLUDE_DIRECTORIES
            ${EGL_INCLUDE_DIR}
            "${WEBCORE_DIR}/platform/graphics/surfaces/egl"
    )
    endif ()

    list(APPEND WebCore_SOURCES
        platform/graphics/opengl/Extensions3DOpenGLCommon.cpp
        platform/graphics/opengl/GLPlatformContext.cpp
        platform/graphics/opengl/GLPlatformSurface.cpp
        platform/graphics/opengl/GraphicsContext3DOpenGLCommon.cpp
        platform/graphics/opengl/TemporaryOpenGLSetting.cpp

        platform/graphics/surfaces/GLTransportSurface.cpp
        platform/graphics/surfaces/GraphicsSurface.cpp
    )

    if (WTF_USE_EGL)
        list(APPEND WebCore_SOURCES
            platform/graphics/surfaces/egl/EGLConfigSelector.cpp
            platform/graphics/surfaces/egl/EGLContext.cpp
            platform/graphics/surfaces/egl/EGLHelper.cpp
            platform/graphics/surfaces/egl/EGLSurface.cpp
            platform/graphics/surfaces/egl/EGLXSurface.cpp
        )
    else ()
        list(APPEND WebCore_SOURCES
            platform/graphics/surfaces/glx/GLXContext.cpp
            platform/graphics/surfaces/glx/GLXSurface.cpp
        )
    endif ()

    if (WTF_USE_OPENGL_ES_2)
        list(APPEND WebCore_SOURCES
            platform/graphics/opengl/Extensions3DOpenGLES.cpp
            platform/graphics/opengl/GraphicsContext3DOpenGLES.cpp
        )
    else ()
        list(APPEND WebCore_SOURCES
            platform/graphics/opengl/Extensions3DOpenGL.cpp
            platform/graphics/opengl/GraphicsContext3DOpenGL.cpp
        )
    endif ()

    if (WTF_USE_EGL)
        list(APPEND WebCore_LIBRARIES
            ${EGL_LIBRARY}
        )
    endif ()
endif ()

if (ENABLE_WEB_AUDIO)
    #list(APPEND WebCore_INCLUDE_DIRECTORIES
    #    "${WEBCORE_DIR}/platform/audio/gstreamer"
    #)
    set(WEB_AUDIO_DIR ${CMAKE_INSTALL_PREFIX}/${DATA_INSTALL_DIR}/webaudio/resources)
    file(GLOB WEB_AUDIO_DATA "${WEBCORE_DIR}/platform/audio/resources/*.wav")
    install(FILES ${WEB_AUDIO_DATA} DESTINATION ${WEB_AUDIO_DIR})
    add_definitions(-DUNINSTALLED_AUDIO_RESOURCES_DIR="${WEBCORE_DIR}/platform/audio/resources")
endif ()

# Directory listing template for FTP/file/gopher directory listings.
install(FILES "${WEBCORE_DIR}/platform/haiku/resources/Directory Listing Template.html"
    DESTINATION ${CMAKE_INSTALL_PREFIX}/${DATA_INSTALL_DIR})

if (ENABLE_SPELLCHECK)
    list(APPEND WebCore_INCLUDE_DIRECTORIES
        ${ENCHANT_INCLUDE_DIRS}
    )
    list(APPEND WebCore_LIBRARIES
        ${ENCHANT_LIBRARIES}
    )
endif ()

if (ENABLE_ACCESSIBILITY)
    list(APPEND WebCore_INCLUDE_DIRECTORIES
        "${WEBCORE_DIR}/accessibility/atk"
        ${ATK_INCLUDE_DIRS}
    )
    list(APPEND WebCore_LIBRARIES
        ${ATK_LIBRARIES}
    )
endif ()

if (USE_TEXTURE_MAPPER)
    # GraphicsLayerTextureMapper.cpp (added by TextureMapper.cmake while
    # USE_COORDINATED_GRAPHICS is off) defines GraphicsLayer::create(), as does
    # GraphicsLayerHaiku.cpp. Exactly one of the two may be compiled.
    include(platform/TextureMapper.cmake)

    if (USE_COORDINATED_GRAPHICS)
        # The coordinated layer tree, its tiles, and SkiaPaintingEngine.
        include(platform/CoordinatedGraphics.cmake)
        # ScrollbarsControllerCoordinated derives from this one.
        list(APPEND WebCore_SOURCES
            platform/generic/ScrollbarsControllerGeneric.cpp
        )
    endif ()

else ()
    list(APPEND WebCore_SOURCES
        platform/graphics/haiku/GraphicsLayerHaiku.cpp
    )
endif ()

# GraphicsContextSkia and the accelerated ImageBuffer backend call into
# GLContext even when they rasterise on the CPU, so Skia needs these whether or
# not TextureMapper is compositing.
if (USE_TEXTURE_MAPPER OR USE_SKIA)
    list(APPEND WebCore_SOURCES
        platform/graphics/egl/GLContext.cpp
        platform/graphics/egl/GLDisplay.cpp

        platform/graphics/haiku/PlatformDisplayHaiku.cpp
    )

    # WebGL: the ANGLE display on top of PlatformDisplayHaiku's EGL display.
    if (ENABLE_WEBGL)
        list(APPEND WebCore_SOURCES
            platform/graphics/angle/PlatformDisplayANGLE.cpp
            platform/graphics/egl/GraphicsContextGLEGL.cpp
        )
    endif ()

    # SkiaGPUAtlas uploads through BitmapTexture and synchronises with GLFence,
    # so both are needed even without TextureMapper compositing. BitmapTexture
    # only wants TextureMapperFlags.h from the texmap directory.
    list(APPEND WebCore_SOURCES
        platform/graphics/egl/BitmapTexture.cpp
        platform/graphics/egl/BitmapTexturePool.cpp
        platform/graphics/egl/GLContextWrapper.cpp
        platform/graphics/egl/GLFence.cpp
        platform/graphics/egl/GLFenceEGL.cpp
        platform/graphics/egl/GLFenceGL.cpp
    )

    list(APPEND WebCore_PRIVATE_INCLUDE_DIRECTORIES
        "${WEBCORE_DIR}/platform/graphics/texmap"
    )


    list(APPEND WebCore_PRIVATE_FRAMEWORK_HEADERS
        platform/graphics/haiku/PlatformDisplayHaiku.h
    )

    list(APPEND WebCore_SYSTEM_INCLUDE_DIRECTORIES
        ${EGL_INCLUDE_DIRS}
        ${OpenGLES2_INCLUDE_DIRS}
    )

    # FindEGL.cmake provides variables only; FindOpenGLES2.cmake provides the
    # OpenGL::GLES imported target.
    list(APPEND WebCore_LIBRARIES
        ${EGL_LIBRARIES}
        OpenGL::GLES
    )
endif ()

list(APPEND WebCore_PRIVATE_FRAMEWORK_HEADERS
    platform/haiku/PopupMenuHaiku.h
    platform/haiku/SearchPopupMenuHaiku.h

    html/InputTypeNames.h
    html/StepRange.h
    platform/DateTimeChooser.h
    platform/DateTimeChooserClient.h
    platform/DateTimeChooserParameters.h

    platform/graphics/haiku/ImageBufferDataHaiku.h
    platform/graphics/haiku/PaintStatisticsHaiku.h
    platform/graphics/Image.h

    inspector/LegacyWebSocketInspectorInstrumentation.h
)

set(CSS_VALUE_PLATFORM_DEFINES "HAVE_OS_DARK_MODE_SUPPORT=1")

if (ENABLE_WEBUSB)
    list(APPEND WebCore_SOURCES
        Modules/webusb/USB.cpp
        Modules/webusb/USBDevice.cpp
        Modules/webusb/USBDescriptors.cpp
        Modules/webusb/USBTransferResultCustom.cpp
        Modules/webhid/HID.cpp
        Modules/webhid/HIDDevice.cpp
    )
endif ()

# Reads BMediaTrack's private members (its extractor), so MediaTrack.h must be
# read there first: not through the precompiled header.
set_source_files_properties(platform/graphics/haiku/MediaTrackSeekHaiku.cpp PROPERTIES
    SKIP_PRECOMPILE_HEADERS ON
)

# The bounded MPD parser catches its own validation exceptions internally.
# Keep exception handling local to this portable parser and outside the PCH.
set_source_files_properties(platform/graphics/haiku/DashManifestHaiku.cpp PROPERTIES
    COMPILE_OPTIONS "-fexceptions"
    SKIP_PRECOMPILE_HEADERS ON
)

if (ENABLE_WEB_BLUETOOTH)
    list(APPEND WebCore_SOURCES
        Modules/webbluetooth/Bluetooth.cpp
        Modules/webbluetooth/BluetoothDevice.cpp
        Modules/webbluetooth/BluetoothGATTObjects.cpp
        Modules/webbluetooth/BluetoothUUID.cpp
        Modules/webbluetooth/ValueEvent.cpp
        platform/bluetooth/haiku/BluetoothTypesHaiku.cpp
        platform/bluetooth/haiku/BluetoothATTClientHaiku.cpp
        platform/bluetooth/haiku/BluetoothGATTHaiku.cpp
    )
endif ()
