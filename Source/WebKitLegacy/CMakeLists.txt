set_property(DIRECTORY . PROPERTY FOLDER "WebKitLegacy")

# Sources.txt names CFNetwork code: Apple's ports only. Haiku lists its sources
# in PlatformHaiku.cmake, and gets Sources.txt's portable files below.
if (APPLE)
    list(APPEND WebKitLegacy_UNIFIED_SOURCE_LIST_FILES
        "Sources.txt"
    )
endif ()

set(WebKitLegacy_SOURCES
    Storage/InProcessIDBServer.cpp
    Storage/StorageAreaImpl.cpp
    Storage/StorageAreaSync.cpp
    Storage/StorageNamespaceImpl.cpp
    Storage/StorageSyncManager.cpp
    Storage/StorageThread.cpp
    Storage/StorageTracker.cpp
    Storage/WebDatabaseProvider.cpp
    Storage/WebStorageNamespaceProvider.cpp

    WebCoreSupport/WebViewGroup.cpp
)

if (NOT APPLE)
    list(APPEND WebKitLegacy_SOURCES
        WebCoreSupport/NetworkStorageSessionMap.cpp
        WebCoreSupport/WebBroadcastChannelRegistry.cpp
        WebCoreSupport/WebResourceLoadScheduler.cpp
    )
endif ()

set(WebKitLegacy_PRIVATE_INCLUDE_DIRECTORIES
    "${CMAKE_BINARY_DIR}"
    "${WEBKITLEGACY_DIR}/Storage"
    "${WEBKITLEGACY_DIR}/WebCoreSupport"
    "${WebKitLegacy_DERIVED_SOURCES_DIR}"
)

set(WebKitLegacy_FRAMEWORKS
    JavaScriptCore
    PAL
    WTF
    WebCore
    bmalloc
)
if (USE_APPLE_INTERNAL_SDK)
    list(APPEND WebKitLegacy_FRAMEWORKS WebKitAdditions)
    list(APPEND WebKitLegacy_PRIVATE_INCLUDE_DIRECTORIES ${WebKitAdditions_HEADERS_DIR})
endif ()

set(WebKitLegacy_INTERFACE_LIBRARIES WebKitLegacy)
if (NOT USE_HEADER_MAPS)
    set(WebKitLegacy_INTERFACE_INCLUDE_DIRECTORIES ${WebKitLegacy_FRAMEWORK_HEADERS_DIR})
endif ()
set(WebKitLegacy_INTERFACE_DEPENDENCIES WebKitLegacy_CopyHeaders)

WEBKIT_FRAMEWORK_DECLARE(WebKitLegacy)
WEBKIT_INCLUDE_CONFIG_FILES_IF_EXISTS()
WEBKIT_FRAMEWORK(WebKitLegacy)
set_target_properties(WebKitLegacy PROPERTIES LINKER_LANGUAGE CXX)

WEBKIT_COPY_FILES(WebKitLegacy_CopyHeaders
    DESTINATION ${WebKitLegacy_HEADERS_DIR}
    FILES ${WebKitLegacy_PUBLIC_FRAMEWORK_HEADERS}
    FLATTENED
)

if (HAIKU)
	WEBKIT_POPULATE_LIBRARY_VERSION(WEBKIT)
	set_target_properties(WebKitLegacy PROPERTIES VERSION ${WEBKIT_VERSION} SOVERSION ${WEBKIT_VERSION_MAJOR})
	install(TARGETS WebKitLegacy DESTINATION "${LIB_INSTALL_DIR}")
endif ()
