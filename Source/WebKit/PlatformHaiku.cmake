include(Headers.cmake)
include(Platform/Curl.cmake)

file(MAKE_DIRECTORY ${DERIVED_SOURCES_HAIKU_API_DIR})

configure_file(UIProcess/API/haiku/WebKitVersion.h.in ${DERIVED_SOURCES_HAIKU_API_DIR}/WebKitVersion.h)

# The port's public header version and the upstream rendering engine version
# are separate. Report the latter from the exact upstream configuration.
set(WebKit_HAIKU_VERSION_CONFIGURATION "${CMAKE_SOURCE_DIR}/Configurations/Version.xcconfig")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${WebKit_HAIKU_VERSION_CONFIGURATION}")
file(READ "${WebKit_HAIKU_VERSION_CONFIGURATION}" WebKit_HAIKU_VERSION_CONTENT)
foreach(WebKit_HAIKU_VERSION_COMPONENT MAJOR MINOR TINY)
    string(REGEX MATCH "(^|\n)${WebKit_HAIKU_VERSION_COMPONENT}_VERSION[ \t]*=[ \t]*([0-9]+);" WebKit_HAIKU_VERSION_MATCH "${WebKit_HAIKU_VERSION_CONTENT}")
    if(NOT WebKit_HAIKU_VERSION_MATCH)
        message(FATAL_ERROR "Missing ${WebKit_HAIKU_VERSION_COMPONENT} engine version in ${WebKit_HAIKU_VERSION_CONFIGURATION}")
    endif()
    set(WebKit_HAIKU_${WebKit_HAIKU_VERSION_COMPONENT}_VERSION "${CMAKE_MATCH_2}")
endforeach()
configure_file(UIProcess/API/haiku/WebKitBuildInfoHaiku.h.in ${DERIVED_SOURCES_HAIKU_API_DIR}/WebKitBuildInfoHaiku.h @ONLY)

list(APPEND WebKit_SOURCES
    # The preferences Summit gives web pages, shared with Android.
    Platform/summit/SummitWebPagePreferences.cpp
    # Fingerprinting protection's noise salt and known-scripts list (#322,
    # #323), shared with Android.
    Platform/summit/SummitFingerprinting.cpp

    NetworkProcess/NetworkDataTaskDataURL.cpp
    NetworkProcess/Classifier/WebResourceLoadStatisticsStore.cpp
    # Web Push (Summit #148): subscriptions and the push service connection.
    NetworkProcess/haiku/WebPushServiceHaiku.cpp

    Platform/IPC/unix/ArgumentCodersUnix.cpp
    Platform/IPC/haiku/ConnectionHaiku.cpp
    Platform/IPC/haiku/MessagePacketHaiku.cpp
    Platform/IPC/haiku/IPCEventHaiku.cpp
    Platform/IPC/haiku/IPCSemaphoreHaiku.cpp
    Platform/IPC/unix/IPCUtilitiesUnix.cpp
    Platform/IPC/haiku/SocketMonitorHaiku.cpp
    Platform/classifier/ResourceLoadStatisticsClassifier.cpp
    Platform/haiku/LoggingHaiku.cpp
    Platform/haiku/ModuleHaiku.cpp
    Platform/haiku/ReadWriteLockHaiku.cpp
    Platform/haiku/StoragePathsHaiku.cpp
    Shared/unix/AuxiliaryProcessMain.cpp
    Shared/haiku/ProcessExecutablePathHaiku.cpp
    Shared/haiku/NativeWebEventsHaiku.cpp
    Shared/haiku/WebMemorySamplerHaiku.cpp
    Shared/haiku/ProcessDiagnosticsHaiku.cpp

    UIProcess/DefaultUndoController.cpp
    UIProcess/API/haiku/WebKitContext.cpp
    UIProcess/API/haiku/WebKitDiagnostics.cpp
    UIProcess/API/haiku/WebKitInfo.cpp
    UIProcess/API/haiku/WebKitInspector.cpp
    UIProcess/API/haiku/APIContentRuleListStoreHaiku.cpp
    UIProcess/API/haiku/WebKitView.cpp
    UIProcess/API/haiku/WebKitViewEmbedding.cpp
    UIProcess/Launcher/haiku/ProcessLauncherHaiku.cpp
    UIProcess/LegacySessionStateCodingNone.cpp
    UIProcess/WebsiteData/haiku/WebsiteDataStoreHaiku.cpp
    UIProcess/haiku/DrawingAreaProxyHaiku.cpp
    UIProcess/haiku/MemoryPressureMonitorHaiku.cpp
    UIProcess/haiku/TextCheckerHaiku.cpp
    UIProcess/haiku/WebPageProxyHaiku.cpp
    UIProcess/haiku/AccessibilityMirrorHaiku.cpp
    UIProcess/haiku/WebColorPickerHaiku.cpp
    UIProcess/haiku/WebDateTimePickerHaiku.cpp
    UIProcess/haiku/WebDataListSuggestionsDropdownHaiku.cpp
    UIProcess/haiku/WebPopupMenuProxyHaiku.cpp
    UIProcess/haiku/WebProcessPoolHaiku.cpp
    UIProcess/haiku/WebView.cpp
    UIProcess/Gamepad/haiku/UIGamepadProviderHaiku.cpp
    # The speech synthesizer's client (not GStreamer-specific).
    UIProcess/gstreamer/WebPageProxyGStreamer.cpp
    UIProcess/haiku/OpenPanelHaiku.cpp
    # WebDriver: the automation client and simulated input.
    UIProcess/haiku/AutomationClientHaiku.cpp
    UIProcess/Automation/haiku/WebAutomationSessionHaiku.cpp
    UIProcess/haiku/WebViewContextHaiku.cpp
    UIProcess/haiku/SitePermissionsHaiku.cpp
    # Summit's built-in ad and tracker blocker (#318).
    UIProcess/haiku/ContentBlockerHaiku.cpp
    # Accelerometers (Generic Sensor API, device motion and orientation).
    UIProcess/Sensors/haiku/SensorBackendHaiku.cpp

    WebProcess/InjectedBundle/haiku/InjectedBundleHaiku.cpp
    WebProcess/WebPage/haiku/WebPageHaiku.cpp
    WebProcess/WebPage/haiku/WebPageAccessibilityHaiku.cpp
    WebProcess/WebPage/haiku/PDFPrintingHaiku.cpp
    WebProcess/haiku/WebProcessDiagnosticsHaiku.cpp
    WebProcess/haiku/WebProcessHaiku.cpp
    WebProcess/haiku/WebProcessMainHaiku.cpp
)

# The WebExtensions implementation, shared with the WPE build for Android.
include(SummitExtensions.cmake)

if (NOT USE_COORDINATED_GRAPHICS)
    # The port's own drawing area and its compositor. Coordinated graphics
    # replaces both, and GraphicsLayerTextureMapper, which LayerTreeHostHaiku
    # is built on, is not compiled beside GraphicsLayerCoordinated.
    list(APPEND WebKit_SOURCES
        WebProcess/WebPage/haiku/DrawingAreaHaiku.cpp
        WebProcess/WebPage/haiku/LayerTreeHostHaiku.cpp
    )
endif ()

if (USE_COORDINATED_GRAPHICS)
    # RenderProcessInfo.h and RendererBufferFormat.h are plain WTF structs that
    # the coordinated renderers all include, and they sit in Shared/glib beside
    # the GLib argument coders. Nothing else in there is picked up: the rest is
    # named for GLib.
    list(APPEND WebKit_PRIVATE_INCLUDE_DIRECTORIES
        "${WEBKIT_DIR}/Shared/glib"
    )

    # The coordinated drawing area paints the page into tiles, which
    # SkiaPaintingEngine can paint on a worker pool, and composites them through
    # TextureMapper. DrawingAreaCoordinatedGraphics is the plain one, as used by
    # the Windows and PlayStation ports; GTK and WPE use a GLib variant instead.
    list(APPEND WebKit_SOURCES
        UIProcess/skia/BackingStoreSkia.cpp

        UIProcess/CoordinatedGraphics/DrawingAreaProxyCoordinatedGraphics.cpp
        UIProcess/haiku/AcceleratedBackingStore.cpp

        WebProcess/WebPage/CoordinatedGraphics/AcceleratedSurface.cpp
        WebProcess/WebPage/CoordinatedGraphics/CompositingRunLoop.cpp
        WebProcess/WebPage/CoordinatedGraphics/CoordinatedSceneState.cpp
        WebProcess/WebPage/CoordinatedGraphics/DrawingAreaCoordinatedGraphicsGLib.cpp
        WebProcess/WebPage/CoordinatedGraphics/FrameRenderer.cpp
        WebProcess/WebPage/CoordinatedGraphics/LayerTreeHost.cpp
        WebProcess/WebPage/CoordinatedGraphics/NonCompositedFrameRenderer.cpp
        WebProcess/WebPage/CoordinatedGraphics/ScrollbarsControllerCoordinated.cpp
        WebProcess/WebPage/CoordinatedGraphics/ScrollingCoordinatorCoordinated.cpp
        WebProcess/WebPage/CoordinatedGraphics/ThreadedCompositor.cpp
    )

    list(APPEND WebKit_MESSAGES_IN_FILES
        UIProcess/glib/AcceleratedBackingStore
        WebProcess/WebPage/CoordinatedGraphics/AcceleratedSurface
    )
endif ()

# Media capture runs in the web process, as on GTK and WPE: the UI process
# asks it for the devices and to check a request's constraints
# (UserMediaCaptureManager, the GLib files, which are portable C++).
if (ENABLE_MEDIA_STREAM)
    list(APPEND WebKit_SOURCES
        UIProcess/glib/UserMediaPermissionRequestManagerProxyGLib.cpp
        WebProcess/glib/UserMediaCaptureManager.cpp
    )
    list(APPEND WebKit_MESSAGES_IN_FILES
        WebProcess/glib/UserMediaCaptureManager
    )
    list(APPEND WebKit_PRIVATE_INCLUDE_DIRECTORIES
        "${WEBKIT_DIR}/WebProcess/glib"
    )
endif ()

# WebRTC: libwebrtc in the web process; its sockets live in the network
# process (NetworkRTCProvider), as on GTK and WPE.
if (USE_LIBWEBRTC)
    list(APPEND WebKit_SOURCES
        NetworkProcess/webrtc/LibWebRTCSocketClient.cpp
        NetworkProcess/webrtc/NetworkRTCMonitor.cpp
        NetworkProcess/webrtc/NetworkRTCProvider.cpp
        NetworkProcess/webrtc/NetworkRTCSharedMonitor.cpp
    )
    list(APPEND WebKit_SYSTEM_INCLUDE_DIRECTORIES
        "${THIRDPARTY_DIR}/libwebrtc/Source/"
        "${THIRDPARTY_DIR}/libwebrtc/Source/webrtc"
        "${THIRDPARTY_DIR}/libwebrtc/Source/third_party/abseil-cpp"
    )
endif ()

if (ENABLE_WEB_AUTHN)
    # This port answers Web Authentication itself. Upstream's Touch ID, NFC
    # and smart card authenticators need platform device access that
    # KunanyiOS does not provide, and their manager and panel go with them;
    # its USB security key code is built below. The WebProcess side is
    # portable and stays.
    list(APPEND WebKit_UNIFIED_SOURCE_EXCLUDES
        "UIProcess/WebAuthentication/WebAuthenticatorCoordinatorProxy\\.cpp"
        "UIProcess/WebAuthentication/WebAuthenticationRequestData\\.cpp"
        "UIProcess/WebAuthentication/AuthenticatorTransportService\\.cpp"
        "UIProcess/WebAuthentication/Authenticator\\.cpp"
        "UIProcess/WebAuthentication/RelatedOriginsValidator\\.cpp"
        "UIProcess/WebAuthentication/fido/"
        "UIProcess/WebAuthentication/Mock/"
        "UIProcess/API/APIWebAuthenticationPanel\\.cpp"
        "UIProcess/API/APIWebAuthenticationAssertionResponse\\.cpp"
    )
    list(APPEND WebKit_SOURCES
        UIProcess/WebAuthentication/haiku/WebAuthenticatorCoordinatorProxyHaiku.cpp
    )
    # USB security keys (#111): upstream's portable CTAP2/U2F code and its
    # HID mock, on a HidService/HidConnection over the WebHID device code
    # (UIProcess/haiku/usb). They stay out of the unified bundles above (their
    # exclusions keep the rest of upstream's manager out) and build on their
    # own.
    list(APPEND WebKit_SOURCES
        UIProcess/WebAuthentication/Authenticator.cpp
        UIProcess/WebAuthentication/AuthenticatorTransportService.cpp
        UIProcess/WebAuthentication/fido/CtapAuthenticator.cpp
        UIProcess/WebAuthentication/fido/CtapHidDriver.cpp
        UIProcess/WebAuthentication/fido/FidoAuthenticator.cpp
        UIProcess/WebAuthentication/fido/FidoService.cpp
        UIProcess/WebAuthentication/fido/U2fAuthenticator.cpp
        UIProcess/WebAuthentication/Mock/MockHidConnection.cpp
        UIProcess/WebAuthentication/Mock/MockHidService.cpp
        UIProcess/WebAuthentication/haiku/HidConnectionHaiku.cpp
        UIProcess/WebAuthentication/haiku/HidServiceHaiku.cpp
        UIProcess/WebAuthentication/haiku/SecurityKeysHaiku.cpp
        UIProcess/WebAuthentication/haiku/SoftSecurityKeyHaiku.cpp
    )
    if (NOT ENABLE_WEBUSB)
        list(APPEND WebKit_SOURCES UIProcess/haiku/usb/HIDDeviceHaiku.cpp)
        list(APPEND WebKit_PRIVATE_INCLUDE_DIRECTORIES "${WEBKIT_DIR}/UIProcess/haiku/usb")
        list(APPEND WebKit_LIBRARIES device)
    endif ()
    list(APPEND WebKit_PRIVATE_INCLUDE_DIRECTORIES
        "${WEBKIT_DIR}/UIProcess/WebAuthentication"
        "${WEBKIT_DIR}/UIProcess/WebAuthentication/haiku"
        "${WEBKIT_DIR}/WebProcess/WebAuthentication"
        "${WEBKIT_DIR}/WebProcess/DigitalCredentials"
        "${WEBKIT_DIR}/WebProcess/cocoa/IdentityDocumentServices"
    )
    list(APPEND WebKit_MESSAGES_IN_FILES
        UIProcess/WebAuthentication/WebAuthenticatorCoordinatorProxy
    )
endif ()

list(APPEND WebKit_PRIVATE_INCLUDE_DIRECTORIES
    "${DERIVED_SOURCES_HAIKU_API_DIR}"
    "${WEBKIT_DIR}/NetworkProcess/unix"
    "${WEBKIT_DIR}/Platform"
    "${WEBKIT_DIR}/Platform/IPC/unix"
    "${WEBKIT_DIR}/Platform/IPC/haiku"
    "${WEBKIT_DIR}/Platform/haiku"
    "${WEBKIT_DIR}/Platform/generic"
    "${WEBKIT_DIR}/Platform/classifier"
    "${WEBKIT_DIR}/Shared/API/c/haiku"
    "${WEBKIT_DIR}/Shared/CoordinatedGraphics"
    "${WEBKIT_DIR}/Shared/unix"
    "${WEBKIT_DIR}/Shared/haiku"
    "${WEBKIT_DIR}/UIProcess/API/C/CoordinatedGraphics"
    "${WEBKIT_DIR}/UIProcess/API/C/haiku"
    "${WEBKIT_DIR}/UIProcess/API/haiku"
    "${WEBKIT_DIR}/UIProcess/haiku"
    "${WEBKIT_DIR}/UIProcess/CoordinatedGraphics"
    "${WEBKIT_DIR}/WebProcess/unix"
    "${WEBKIT_DIR}/WebProcess/WebCoreSupport/haiku"
    "${WEBKIT_DIR}/WebProcess/WebPage/CoordinatedGraphics"
    "${WEBKIT_DIR}/WebProcess/WebPage/haiku"
    ${LIBXML2_INCLUDE_DIR}
    ${LIBXSLT_INCLUDE_DIRS}
    ${SQLITE_INCLUDE_DIRS}
    ${WTF_DIR}
    "${DERIVED_SOURCES_WEBCORE_DIR}"
)

list(APPEND WebKit_LIBRARIES
    ${CMAKE_DL_LIBS}
    # BFilePanel, for <input type=file> (OpenPanelHaiku.cpp).
    tracker
    # BJoystick, for gamepads (UIGamepadProviderHaiku.cpp), and
    # set_mouse_position, for pointer lock (WebKitView.cpp).
    device
    game
    ${FONTCONFIG_LIBRARIES}
    ${FREETYPE2_LIBRARIES}
    ${JPEG_LIBRARIES}
    ${LIBXML2_LIBRARIES}
    ${OPENGL_LIBRARIES}
    ${PNG_LIBRARIES}
    ${SQLITE_LIBRARIES}
)

if (USE_TEXTURE_MAPPER)
    # LayerTreeHostHaiku.cpp calls OpenGL ES 2 directly.
    list(APPEND WebKit_SYSTEM_INCLUDE_DIRECTORIES
        ${EGL_INCLUDE_DIRS}
        ${OpenGLES2_INCLUDE_DIRS}
    )
    list(APPEND WebKit_LIBRARIES
        ${EGL_LIBRARIES}
        OpenGL::GLES
    )
endif ()

# Server certificates are identified by their SHA-256 and described from their
# DER data when the user is asked whether to trust one (WebView.cpp).
list(APPEND WebKit_LIBRARIES OpenSSL::Crypto)

if (ENABLE_WK_WEB_EXTENSIONS)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(LIBZIP REQUIRED IMPORTED_TARGET libzip>=1.11)
    list(APPEND WebKit_LIBRARIES PkgConfig::LIBZIP OpenSSL::Crypto)
endif ()

if (USE_SKIA)
    # Brings the Skia coders, including the one for FontPlatformSerializedData,
    # which is a different struct under Skia than the Haiku one below.
    include(Platform/Skia.cmake)
else ()
    list(APPEND WebKit_SERIALIZATION_IN_FILES
        Shared/haiku/WebCoreFontHaiku.serialization.in
    )
endif ()

# main() with the crash handler that reports crashes to the host
# (BWebKitCrashReport). Its debugger() replaces libroot's for every library
# of the process, so it must be in the executable's dynamic symbols.
list(APPEND WebProcess_SOURCES
    WebProcess/EntryPoint/haiku/WebProcessMain.cpp
)

find_program(HAIKU_RESOURCE_COMPILER rc REQUIRED)
find_program(HAIKU_RESOURCE_LINKER xres REQUIRED)
set_property(TARGET WebProcess APPEND PROPERTY LINK_DEPENDS "${WEBKIT_DIR}/WebProcess/haiku/WebProcess.rdef")
target_link_options(WebProcess PRIVATE "LINKER:--export-dynamic-symbol=debugger")
add_custom_command(TARGET WebProcess POST_BUILD
    COMMAND ${HAIKU_RESOURCE_COMPILER} -o "$<TARGET_FILE_DIR:WebProcess>/WebProcess.rsrc" "${WEBKIT_DIR}/WebProcess/haiku/WebProcess.rdef"
    COMMAND ${HAIKU_RESOURCE_LINKER} -o "$<TARGET_FILE:WebProcess>" "$<TARGET_FILE_DIR:WebProcess>/WebProcess.rsrc"
    VERBATIM
)

list(APPEND NetworkProcess_SOURCES
    NetworkProcess/EntryPoint/unix/NetworkProcessMain.cpp
)

list(APPEND WebProcess_LIBRARIES
    ${LIBXML2_LIBRARIES}
    ${LIBXSLT_LIBRARIES}
    ${OPENGL_LIBRARIES}
    ${SQLITE_LIBRARIES}
)

# Haiku's runtime_loader binds every symbol when it loads an image and looks
# each one up in the images breadth-first, in load order, the executable's
# own list first. libbe, libstdc++ and libroot (SysV hash tables only) came
# last and look up most of their own symbols, and nearly every library looks
# up symbols in libroot or libstdc++: right after libWebKit they are searched
# first. A model of the lookups halves the work of a web process start
# (tools/pi/lookup-scenarios.py); none of these libraries defines a symbol
# another one in the list does, so nothing binds differently.
list(INSERT WebProcess_LIBRARIES 1 JavaScriptCore be stdc++ root)
list(INSERT NetworkProcess_LIBRARIES 1 JavaScriptCore be stdc++ root)

# CMake drops the JavaScriptCore above for the one libWebKit brings in, at
# the end of the line, so it was loaded after a dozen libraries. libWebKit
# looks up 49,000 symbols in it (the method tables of its JS wrappers), each
# one through libbe, libstdc++ and libroot's SysV tables first: more than half
# of a web process's symbol lookup work. Link options come before the objects
# and libraries, so these two are loaded first.
cmake_language(DEFER CALL target_link_options WebProcess BEFORE PRIVATE
    $<TARGET_LINKER_FILE:WebKit> $<TARGET_LINKER_FILE:JavaScriptCore>)
cmake_language(DEFER CALL target_link_options NetworkProcess BEFORE PRIVATE
    $<TARGET_LINKER_FILE:WebKit> $<TARGET_LINKER_FILE:JavaScriptCore>)

# libWebKit also binds its own data symbols when it is linked (after the
# -Bsymbolic-functions of OptionsHaiku.cmake, so this one wins): the 43,000
# lookups of its own type_info objects, vtables and statics at every load
# become relative relocations (111k symbol relocations -> 69k), and a bare web
# process loads in 111 ms instead of 136 on the X399. The binding changes
# only where an image searched before libWebKit defines the same symbol, and
# libWebKit comes right after the executable in all three processes; the
# executables define only Haiku's ABI markers, the WebCore::Headroom
# constants and some libstdc++ shared_ptr type_info objects, none of which
# depends on being one object.
cmake_language(DEFER CALL target_link_options WebKit PRIVATE -Wl,-Bsymbolic)

add_custom_target(forwarding-headerHaiku
    COMMAND ${PERL_EXECUTABLE} ${WEBKIT_DIR}/Scripts/generate-forwarding-headers.pl ${WEBKIT_DIR} ${DERIVED_SOURCES_WEBKIT_DIR}/include haiku
    COMMAND ${PERL_EXECUTABLE} ${WEBKIT_DIR}/Scripts/generate-forwarding-headers.pl ${WEBKIT_DIR} ${DERIVED_SOURCES_WEBKIT_DIR}/include CoordinatedGraphics
)

set(WEBKIT_EXTRA_DEPENDENCIES
    forwarding-headerHaiku
)

add_definitions(
    -DLIBEXECDIR=\"${EXEC_INSTALL_DIR}\"
    -DWEBPROCESSNAME=\"WebProcess\"
    -DPLUGINPROCESSNAME=\"PluginProcess\"
    -DNETWORKPROCESSNAME=\"NetworkProcess\"
)


set(WebKit_FORWARDING_HEADERS_DIRECTORIES
   Shared/API/c
   Shared/API/c/haiku
   UIProcess/API/C
   Platform/IPC/unix
   WebProcess/InjectedBundle/API/c
)

list(APPEND WebKit_PUBLIC_FRAMEWORK_HEADERS
    Shared/API/c/haiku/WKBaseHaiku.h
    UIProcess/API/haiku/WebKitContext.h
    UIProcess/API/haiku/WebKitEmbedding.h
    UIProcess/API/haiku/WebKitExtensionPermission.h
    UIProcess/API/haiku/WebKitInfo.h
    UIProcess/API/haiku/WebKitInspector.h
    UIProcess/API/haiku/WebKitView.h
)

# Keep private native lock/TLS ABI headers confined to the compatibility unit.
# Native MutexLocker collides with the WTF alias in the WebKit precompiled header.
set_source_files_properties(Platform/haiku/ReadWriteLockHaiku.cpp PROPERTIES
    SKIP_PRECOMPILE_HEADERS ON
    INCLUDE_DIRECTORIES "/system/develop/headers/private/shared;/system/develop/headers/private/libroot;/system/develop/headers/private/system"
)


if (ENABLE_WEBUSB)
    list(APPEND WebKit_SOURCES
        UIProcess/haiku/usb/USBDeviceSessionHaiku.cpp
        UIProcess/haiku/usb/WebUSBBrokerHaiku.cpp
        UIProcess/haiku/usb/HIDDeviceHaiku.cpp
        UIProcess/haiku/usb/WebHIDBrokerHaiku.cpp
    )
    list(APPEND WebKit_PRIVATE_INCLUDE_DIRECTORIES "${WEBKIT_DIR}/UIProcess/haiku/usb")
    list(APPEND WebKit_LIBRARIES device)
endif ()

if (ENABLE_WEB_BLUETOOTH)
    list(APPEND WebKit_SOURCES
        UIProcess/haiku/bluetooth/BluetoothSessionHaiku.cpp
        UIProcess/haiku/bluetooth/WebBluetoothBrokerHaiku.cpp
    )
    list(APPEND WebKit_PRIVATE_INCLUDE_DIRECTORIES "${WEBKIT_DIR}/UIProcess/haiku/bluetooth" "${WEBCORE_DIR}/platform/bluetooth/haiku")
    # Native kit headers are isolated from WebKit's precompiled header.
    set_source_files_properties(UIProcess/haiku/bluetooth/BluetoothSessionHaiku.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
endif ()

# WebTransport over HTTP/3 (Summit #176): QUIC from ngtcp2 on OpenSSL 3.5's
# QUIC TLS interface, QPACK from nghttp3; the session and stream protocol
# are the port's own (NetworkProcess/webtransport/haiku). Without the
# libraries the files build without QUIC and WebTransport stays
# off. HAIKU_QUIC_ROOT points at a tree with develop/headers and develop/lib
# when the libraries are not in the sysroot.
list(APPEND WebKit_SOURCES
    NetworkProcess/webtransport/haiku/NetworkTransportSessionHaiku.cpp
    NetworkProcess/webtransport/haiku/NetworkTransportStreamHaiku.cpp
    NetworkProcess/webtransport/haiku/WebTransportQuicConnectionHaiku.cpp
)
# An existing CMake build can switch between the SDK and a private prefix.
if (NOT "${HAIKU_QUIC_ROOT}" STREQUAL "${_HAIKU_LAST_QUIC_ROOT}")
    foreach (_entry HAIKU_NGTCP2_INCLUDE_DIR HAIKU_NGHTTP3_INCLUDE_DIR HAIKU_NGTCP2_LIBRARY HAIKU_NGTCP2_CRYPTO_OSSL_LIBRARY HAIKU_NGHTTP3_LIBRARY)
        unset(${_entry} CACHE)
    endforeach ()
    set(_HAIKU_LAST_QUIC_ROOT "${HAIKU_QUIC_ROOT}" CACHE INTERNAL "Last configured Haiku QUIC prefix")
endif ()
if (HAIKU_QUIC_ROOT)
    set(_haiku_quic_find_options PATHS "${HAIKU_QUIC_ROOT}/develop/headers" "${HAIKU_QUIC_ROOT}/develop/lib" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
endif ()
find_path(HAIKU_NGTCP2_INCLUDE_DIR ngtcp2/ngtcp2_crypto_ossl.h ${_haiku_quic_find_options})
find_path(HAIKU_NGHTTP3_INCLUDE_DIR nghttp3/nghttp3.h ${_haiku_quic_find_options})
find_library(HAIKU_NGTCP2_LIBRARY ngtcp2 ${_haiku_quic_find_options})
find_library(HAIKU_NGTCP2_CRYPTO_OSSL_LIBRARY ngtcp2_crypto_ossl ${_haiku_quic_find_options})
find_library(HAIKU_NGHTTP3_LIBRARY nghttp3 ${_haiku_quic_find_options})
if (HAIKU_NGTCP2_INCLUDE_DIR AND HAIKU_NGHTTP3_INCLUDE_DIR AND HAIKU_NGTCP2_LIBRARY AND HAIKU_NGTCP2_CRYPTO_OSSL_LIBRARY AND HAIKU_NGHTTP3_LIBRARY)
    message(STATUS "WebTransport: ngtcp2 ${HAIKU_NGTCP2_LIBRARY}, nghttp3 ${HAIKU_NGHTTP3_LIBRARY}")
    set_source_files_properties(NetworkProcess/webtransport/haiku/WebTransportQuicConnectionHaiku.cpp PROPERTIES
        SKIP_PRECOMPILE_HEADERS ON
        COMPILE_DEFINITIONS HAVE_HAIKU_WEBTRANSPORT_QUIC=1
        INCLUDE_DIRECTORIES "${HAIKU_NGTCP2_INCLUDE_DIR};${HAIKU_NGHTTP3_INCLUDE_DIR}"
    )
    # Keep private archive symbols out of the embedding application's namespace.
    target_link_options(WebKit PRIVATE "LINKER:--exclude-libs,libngtcp2_crypto_ossl.a:libngtcp2.a:libnghttp3.a")
    list(APPEND WebKit_LIBRARIES ${HAIKU_NGTCP2_CRYPTO_OSSL_LIBRARY} ${HAIKU_NGTCP2_LIBRARY} ${HAIKU_NGHTTP3_LIBRARY} OpenSSL::SSL OpenSSL::Crypto)
else ()
    message(STATUS "WebTransport: off (ngtcp2, ngtcp2_crypto_ossl or nghttp3 not found)")
    set_source_files_properties(NetworkProcess/webtransport/haiku/WebTransportQuicConnectionHaiku.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
endif ()
