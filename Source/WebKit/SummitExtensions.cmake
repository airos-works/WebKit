# Summit's WebExtensions implementation (Firefox, Chrome and Safari web
# extensions), shared by the Haiku port (air/OS) and the WPE port on Android.
# The code lives mostly in */Extensions/haiku and is compiled where
# USE(SUMMIT_EXTENSIONS) is set (OptionsHaiku.cmake, OptionsWPE.cmake).
# The embedder side (the browser's tabs, windows, prompts) is per port.

list(APPEND WebKit_PRIVATE_INCLUDE_DIRECTORIES
    "${WEBKIT_DIR}/Platform/summit"
)

# The browser registries the WebExtensions code works with (tabs, browser
# commands, permission prompts, downloads, containers), with Haiku's types
# from SummitHaikuTypes.h.
list(APPEND WebKit_SOURCES
    UIProcess/haiku/BrowserTabRegistryHaiku.cpp
    UIProcess/haiku/BrowserCommandBrokerHaiku.cpp
    UIProcess/haiku/ExtensionPermissionPromptHaiku.cpp
    UIProcess/haiku/DownloadRegistryHaiku.cpp
    UIProcess/haiku/ContextualIdentitiesHaiku.cpp
    UIProcess/haiku/ExtensionPackageRegistryHaiku.cpp
)

list(APPEND WebKit_SOURCES
    UIProcess/Extensions/haiku/WebExtensionArchiveHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionCRXHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionDeclarativeNetRequestURLFilter.cpp
    UIProcess/Extensions/haiku/WebExtensionDeclarativeNetRequestRulesHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionContextDeclarativeNetRequestHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionPackageSnapshotHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionStagingDirectoryHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionContextHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionContextPermissionsHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionContextActionsHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionMessagePortHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionActionHaiku.cpp
    UIProcess/Extensions/WebExtensionCommand.cpp
    UIProcess/Extensions/haiku/WebExtensionCommandHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionContextCommandsHaiku.cpp
    UIProcess/Extensions/haiku/ExtensionActionPopupHaiku.cpp
    Shared/Extensions/WebExtensionCommandShortcut.cpp
    Shared/Extensions/WebExtensionCommandSettings.cpp
    Shared/Extensions/WebExtensionPermissionState.cpp
    Shared/Extensions/WebExtensionActionDetails.cpp
    UIProcess/Extensions/haiku/WebExtensionContextAPIActionHaiku.cpp
    WebProcess/Extensions/API/WebExtensionAPIAction.cpp
    Shared/Extensions/WebExtensionCookieStoreIdentifier.cpp
    Shared/Extensions/WebExtensionPackageFamily.cpp
    Shared/Extensions/WebExtensionCookieQueryParser.cpp
    Shared/Extensions/WebExtensionCookieWriteParser.cpp
    WebProcess/Extensions/Bindings/JSWebExtensionCookieParameters.cpp
    WebProcess/Extensions/API/WebExtensionAPICookies.cpp
    Shared/Extensions/WebExtensionMenuItemParser.cpp
    Shared/Extensions/WebExtensionMenuItemTree.cpp
    UIProcess/Extensions/WebExtensionMenuItem.cpp
    UIProcess/Extensions/haiku/WebExtensionMenuItemHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionContextAPIMenusHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionContextMenusHaiku.cpp
    WebProcess/Extensions/Bindings/JSWebExtensionMenuItemParameters.cpp
    WebProcess/Extensions/API/WebExtensionAPIMenus.cpp
    WebProcess/Extensions/API/WebExtensionMenuClickHandlerStore.cpp
    UIProcess/Extensions/haiku/WebExtensionContextAPICookiesHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionCookieHostAccess.cpp
    UIProcess/Extensions/haiku/WebExtensionActiveTabGrant.cpp
    Shared/Extensions/WebExtensionWindowQueryParser.cpp
    WebProcess/Extensions/Bindings/JSWebExtensionWindowParameters.cpp
    WebProcess/Extensions/API/WebExtensionAPIWindows.cpp
    WebProcess/Extensions/API/WebExtensionAPIWindowsEvent.cpp
    UIProcess/Extensions/haiku/WebExtensionContextWindowsHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionContextAPIWindowsHaiku.cpp
    Shared/Extensions/WebExtensionTabQueryParser.cpp
    Shared/Extensions/WebExtensionTabScriptParser.cpp
    Shared/Extensions/WebExtensionTabScriptTarget.cpp
    UIProcess/Extensions/haiku/WebExtensionContextAPITabsHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionContextAPITabScriptHaiku.cpp
    WebProcess/Extensions/API/WebExtensionAPITabs.cpp
    WebProcess/Extensions/WebExtensionTabScriptExecution.cpp
    WebProcess/Extensions/API/WebExtensionAPIExtension.cpp
    UIProcess/Extensions/haiku/WebExtensionContextAPIExtensionHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionContextAPIPermissionsHaiku.cpp
    WebProcess/Extensions/API/WebExtensionAPIPermissions.cpp
    WebProcess/Extensions/API/WebExtensionAPICommands.cpp
    UIProcess/Extensions/haiku/WebExtensionContextBackgroundHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionControllerAPITestHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionControllerConfigurationHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionControllerHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionTabHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionWindowHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionContextTabsHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionContextWebNavigationHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionStateHaiku.cpp
    UIProcess/Extensions/haiku/WebExtensionURLSchemeHandlerHaiku.cpp
)

if (ENABLE_WK_WEB_EXTENSIONS)
    list(APPEND WebKit_CPP_BINDINGS_IN_FILES
        WebProcess/Extensions/Interfaces/WebExtensionAPIDeclarativeNetRequest
        WebProcess/Extensions/Interfaces/WebExtensionAPIDownloads
        WebProcess/Extensions/Interfaces/WebExtensionAPIFind
        WebProcess/Extensions/Interfaces/WebExtensionAPIIdle
        WebProcess/Extensions/Interfaces/WebExtensionAPIManagement
        WebProcess/Extensions/Interfaces/WebExtensionAPINotificationsHaiku
        WebProcess/Extensions/Interfaces/WebExtensionAPIOffscreen
        WebProcess/Extensions/Interfaces/WebExtensionAPIPrivacy
        WebProcess/Extensions/Interfaces/WebExtensionAPIPrivacyCategory
        WebProcess/Extensions/Interfaces/WebExtensionAPIPrivacySetting
        WebProcess/Extensions/Interfaces/WebExtensionAPIProxy
        WebProcess/Extensions/Interfaces/WebExtensionAPIScripting
        WebProcess/Extensions/Interfaces/WebExtensionAPIUserScripts
        WebProcess/Extensions/Interfaces/WebExtensionAPIContentScriptsHaiku
        WebProcess/Extensions/Interfaces/WebExtensionAPIRegisteredContentScriptHaiku
        WebProcess/Extensions/Interfaces/WebExtensionAPIHistory
        WebProcess/Extensions/Interfaces/WebExtensionAPIBookmarksHaiku
        WebProcess/Extensions/Interfaces/WebExtensionAPISearch
        WebProcess/Extensions/Interfaces/WebExtensionAPIOmnibox
        WebProcess/Extensions/Interfaces/WebExtensionAPITheme
        WebProcess/Extensions/Interfaces/WebExtensionAPIBrowsingData
        WebProcess/Extensions/Interfaces/WebExtensionAPISessions
        WebProcess/Extensions/Interfaces/WebExtensionAPIContextualIdentities
        WebProcess/Extensions/Interfaces/WebExtensionAPITabGroups
        WebProcess/Extensions/Interfaces/WebExtensionAPISidebarActionHaiku
        WebProcess/Extensions/Interfaces/WebExtensionAPIDebuggerHaiku
        WebProcess/Extensions/Interfaces/WebExtensionAPIDOMHaiku
        WebProcess/Extensions/Interfaces/WebExtensionAPIIdentity
        WebProcess/Extensions/Interfaces/WebExtensionAPIDevToolsHaiku
        WebProcess/Extensions/Interfaces/WebExtensionAPIDevToolsElementsPanelHaiku
        WebProcess/Extensions/Interfaces/WebExtensionAPIDevToolsExtensionPanelHaiku
        WebProcess/Extensions/Interfaces/WebExtensionAPIDevToolsInspectedWindowHaiku
        WebProcess/Extensions/Interfaces/WebExtensionAPIDevToolsNetworkHaiku
        WebProcess/Extensions/Interfaces/WebExtensionAPIDevToolsPanelsHaiku
        # Namespaces of enum objects only (#360).
        WebProcess/Extensions/Interfaces/WebExtensionAPIEvents
        WebProcess/Extensions/Interfaces/WebExtensionAPITypes
        # Firefox's clipboard.setImageData (#362).
        WebProcess/Extensions/Interfaces/WebExtensionAPIClipboardHaiku
        # Developer tools extension objects (#396).
        WebProcess/Extensions/Interfaces/WebExtensionAPIDevToolsButtonHaiku
        WebProcess/Extensions/Interfaces/WebExtensionAPIDevToolsExtensionSidebarPaneHaiku
        WebProcess/Extensions/Interfaces/WebExtensionAPIDevToolsPerformanceHaiku
        WebProcess/Extensions/Interfaces/WebExtensionAPIDevToolsRecorderHaiku
        WebProcess/Extensions/Interfaces/WebExtensionAPIDevToolsResourceHaiku
        # Summit #393-#395.
        WebProcess/Extensions/Interfaces/WebExtensionAPITts
        WebProcess/Extensions/Interfaces/WebExtensionAPIDeclarativeContent
        WebProcess/Extensions/Interfaces/WebExtensionAPIDeclarativeContentEvent
        WebProcess/Extensions/Interfaces/WebExtensionAPITopSites
        WebProcess/Extensions/Interfaces/WebExtensionAPIPublicSuffix
        WebProcess/Extensions/Interfaces/WebExtensionAPIReadingList
        WebProcess/Extensions/Interfaces/WebExtensionAPIPower
        WebProcess/Extensions/Interfaces/WebExtensionAPISystem
        WebProcess/Extensions/Interfaces/WebExtensionAPISystemInfoHaiku
        WebProcess/Extensions/Interfaces/WebExtensionAPISystemStorage
        WebProcess/Extensions/Interfaces/WebExtensionAPISystemDisplay
        WebProcess/Extensions/Interfaces/WebExtensionAPIFontSettings
        WebProcess/Extensions/Interfaces/WebExtensionAPIPageCapture
        WebProcess/Extensions/Interfaces/WebExtensionAPIDns
        WebProcess/Extensions/Interfaces/WebExtensionAPIBrowserSettingHaiku
        WebProcess/Extensions/Interfaces/WebExtensionAPIBrowserSettings
        WebProcess/Extensions/Interfaces/WebExtensionAPIBrowserSettingsColorManagement
        WebProcess/Extensions/Interfaces/WebExtensionAPICaptivePortal
        WebProcess/Extensions/Interfaces/WebExtensionAPIContentSettings
        WebProcess/Extensions/Interfaces/WebExtensionAPIContentSetting
        WebProcess/Extensions/Interfaces/WebExtensionAPITabCapture
        WebProcess/Extensions/Interfaces/WebExtensionAPIDesktopCapture
    )
    # The scripting and declarativeNetRequest namespaces use the C++ bindings here, not the Objective-C ones.
    list(REMOVE_ITEM WebKit_BINDINGS_IN_FILES
        WebProcess/Extensions/Interfaces/WebExtensionAPIDeclarativeNetRequest
        WebProcess/Extensions/Interfaces/WebExtensionAPIOffscreen
        WebProcess/Extensions/Interfaces/WebExtensionAPIScripting
    )
    list(APPEND WebKit_SOURCES
        UIProcess/Extensions/haiku/WebExtensionContextAPIDeclarativeNetRequestHaiku.cpp
        UIProcess/Extensions/haiku/WebExtensionContextAPIDownloadsHaiku.cpp
        UIProcess/Extensions/haiku/WebExtensionDownloadsHaiku.cpp
        WebProcess/Extensions/API/WebExtensionAPIDeclarativeNetRequest.cpp
        WebProcess/Extensions/API/WebExtensionAPIDownloads.cpp
        WebProcess/Extensions/API/WebExtensionAPIFind.cpp
        WebProcess/Extensions/API/WebExtensionAPIIdle.cpp
        WebProcess/Extensions/WebExtensionBackgroundActivityHaiku.cpp
        UIProcess/Extensions/haiku/WebExtensionIdleMonitorHaiku.cpp
        WebProcess/Extensions/API/WebExtensionAPIManagement.cpp
        WebProcess/Extensions/API/WebExtensionAPINotificationsHaiku.cpp
        WebProcess/Extensions/API/WebExtensionAPIOffscreen.cpp
        UIProcess/Extensions/haiku/WebExtensionContextAPIOffscreenHaiku.cpp
        WebProcess/Extensions/API/WebExtensionAPIPrivacy.cpp
        WebProcess/Extensions/API/WebExtensionAPIProxy.cpp
        Shared/Extensions/WebExtensionPrivacySettingsHaiku.cpp
        UIProcess/Extensions/haiku/WebExtensionContextAPIPrivacyHaiku.cpp
        UIProcess/Extensions/haiku/WebExtensionContextAPIProxyHaiku.cpp
        UIProcess/Extensions/haiku/WebExtensionPrivacyControllerHaiku.cpp
        Shared/Extensions/WebExtensionTabCommandParser.cpp
        UIProcess/Extensions/haiku/WebExtensionContextAPINativeMessagingHaiku.cpp
        UIProcess/Extensions/haiku/WebExtensionContextAPIScriptingHaiku.cpp
        UIProcess/Extensions/haiku/WebExtensionContextAPITabCommandsHaiku.cpp
        UIProcess/Extensions/haiku/WebExtensionContextBrowserCommandsHaiku.cpp
        UIProcess/Extensions/haiku/WebExtensionTabCommandsHaiku.cpp
        UIProcess/Extensions/haiku/WebExtensionTabsExtraHaiku.cpp
        WebProcess/Extensions/API/WebExtensionAPIScripting.cpp
        WebProcess/Extensions/API/WebExtensionAPIUserScripts.cpp
        WebProcess/Extensions/API/WebExtensionAPIContentScriptsHaiku.cpp
        WebProcess/Extensions/API/WebExtensionAPIHistory.cpp
        WebProcess/Extensions/API/WebExtensionAPIBookmarksHaiku.cpp
        WebProcess/Extensions/API/WebExtensionAPISearch.cpp
        WebProcess/Extensions/API/WebExtensionAPIOmnibox.cpp
        WebProcess/Extensions/API/WebExtensionAPITheme.cpp
        UIProcess/Extensions/haiku/WebExtensionContextUIHaiku.cpp
        WebProcess/Extensions/API/WebExtensionAPIBrowsingData.cpp
        WebProcess/Extensions/API/WebExtensionAPISessions.cpp
        WebProcess/Extensions/API/WebExtensionAPIContextualIdentities.cpp
        UIProcess/Extensions/haiku/WebExtensionContextAPIContextualIdentitiesHaiku.cpp
        WebProcess/Extensions/API/WebExtensionAPITabGroups.cpp
        WebProcess/Extensions/API/WebExtensionAPISidebarActionHaiku.cpp
        WebProcess/Extensions/API/WebExtensionAPIDebuggerHaiku.cpp
        WebProcess/Extensions/API/WebExtensionAPIDOMHaiku.cpp
        UIProcess/Extensions/haiku/WebExtensionContextAPIDebuggerHaiku.cpp
        WebProcess/Extensions/API/WebExtensionAPIIdentity.cpp
        WebProcess/Extensions/API/WebExtensionAPIDevToolsHaiku.cpp
        UIProcess/Extensions/haiku/WebExtensionContextAPIDevToolsHaiku.cpp
        # Every namespace's enum objects and constants (#360).
        WebProcess/Extensions/API/WebExtensionAPIEnumsSummit.cpp
        WebProcess/Extensions/API/WebExtensionAPIClipboardHaiku.cpp
        # chrome.management and runtime's update and uninstall functions (#388, #390).
        UIProcess/Extensions/haiku/WebExtensionContextAPIManagementHaiku.cpp
        # Summit #393-#395.
        UIProcess/Extensions/haiku/WebExtensionContextAPINamespacesHaiku.cpp
        WebProcess/Extensions/API/WebExtensionAPINamespacesHaiku.cpp
        WebProcess/Extensions/API/WebExtensionAPITts.cpp
        WebProcess/Extensions/API/WebExtensionAPIDeclarativeContent.cpp
        WebProcess/Extensions/API/WebExtensionAPITopSites.cpp
        WebProcess/Extensions/API/WebExtensionAPIPublicSuffix.cpp
        WebProcess/Extensions/API/WebExtensionAPIReadingList.cpp
        WebProcess/Extensions/API/WebExtensionAPIPower.cpp
        WebProcess/Extensions/API/WebExtensionAPISystem.cpp
        WebProcess/Extensions/API/WebExtensionAPIFontSettings.cpp
        WebProcess/Extensions/API/WebExtensionAPIPageCapture.cpp
        WebProcess/Extensions/API/WebExtensionAPIDns.cpp
        WebProcess/Extensions/API/WebExtensionAPIBrowserSettings.cpp
        WebProcess/Extensions/API/WebExtensionAPIContentSettings.cpp
        WebProcess/Extensions/API/WebExtensionAPICapturesHaiku.cpp
    )
endif ()

# Blocking webRequest (onBeforeRequest/onBeforeSendHeaders/onHeadersReceived/onAuthRequired).
if (ENABLE_WK_WEB_EXTENSIONS)
    list(APPEND WebKit_SOURCES
        Shared/Extensions/WebExtensionWebRequestDecisionHaiku.cpp
        Shared/Extensions/WebExtensionWebRequestMergeHaiku.cpp
        UIProcess/Extensions/haiku/WebExtensionContextWebRequestBlockingHaiku.cpp
        UIProcess/Extensions/haiku/WebExtensionControllerWebRequestBlockingHaiku.cpp
        # Firefox's StreamFilter, declarativeNetRequest response headers,
        # webRequest details and cache hits in the network process (#366-#383).
        NetworkProcess/NetworkResourceLoaderHaiku.cpp
        NetworkProcess/NetworkStreamFilterHaiku.cpp
        UIProcess/Extensions/haiku/WebExtensionContextWebRequestQueryHaiku.cpp
        WebProcess/Extensions/API/WebExtensionAPIWebRequestStreamFilterHaiku.cpp
    )
    list(APPEND WebKit_SERIALIZATION_IN_FILES
        Shared/Extensions/WebExtensionWebRequestGateResultHaiku.serialization.in
    )
endif ()

# Ports without the Haiku API: the browser command codes come from the Haiku
# API header that documents them (UIProcess/API/haiku/WebKitContext.h), and
# commands are NativeBrowserCommand objects instead of BMessages.
if (NOT PORT STREQUAL "Haiku")
    set(_summitContextHeader "${WEBKIT_DIR}/UIProcess/API/haiku/WebKitContext.h")
    file(MAKE_DIRECTORY "${WebKit_DERIVED_SOURCES_DIR}")
    set(_summitViewHeader "${WEBKIT_DIR}/UIProcess/API/haiku/WebKitView.h")
    set(_summitPermissionHeader "${WEBKIT_DIR}/UIProcess/API/haiku/WebKitExtensionPermission.h")
    execute_process(COMMAND ${Python_EXECUTABLE} "${WEBKIT_DIR}/Scripts/generate-browser-command-codes.py"
        "${WebKit_DERIVED_SOURCES_DIR}/WebKitBrowserCommandCodes.h" "${_summitContextHeader}" "${_summitViewHeader}" "${_summitPermissionHeader}"
        RESULT_VARIABLE _summitResult)
    if (_summitResult)
        message(FATAL_ERROR "generate-browser-command-codes.py failed")
    endif ()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_summitContextHeader}" "${_summitViewHeader}" "${_summitPermissionHeader}")
    # XPI and CRX archives (Haiku finds libzip in PlatformHaiku.cmake).
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SUMMIT_LIBZIP REQUIRED IMPORTED_TARGET libzip>=1.11)
    list(APPEND WebKit_LIBRARIES PkgConfig::SUMMIT_LIBZIP)

    list(APPEND WebKit_SOURCES
        Platform/summit/StoragePathsWPE.cpp
        UIProcess/Extensions/wpe/ExtensionWebViewWPE.cpp
        UIProcess/Extensions/wpe/SummitExtensionsWPE.cpp
        UIProcess/Extensions/wpe/ExtensionActionPopupWPE.cpp
        UIProcess/Extensions/wpe/NativeBrowserCommandWPE.cpp
    )
    # The Haiku port's own headers the shared code includes by name (all
    # named *Haiku.h, so none can stand in for a WPE header of the same name):
    # forwarding headers in one directory, not the Haiku directories themselves.
    set(_summitForwardingDir "${WebKit_DERIVED_SOURCES_DIR}/SummitHaikuHeaders")
    file(MAKE_DIRECTORY "${_summitForwardingDir}")
    file(GLOB _summitHaikuHeaders
        "${WEBKIT_DIR}/Platform/haiku/*Haiku.h"
        "${WEBKIT_DIR}/Shared/haiku/*Haiku.h"
        "${WEBKIT_DIR}/UIProcess/haiku/*Haiku.h"
        "${WEBKIT_DIR}/UIProcess/Extensions/haiku/*.h")
    foreach (_header IN LISTS _summitHaikuHeaders)
        get_filename_component(_name "${_header}" NAME)
        set(_forward "#include \"${_header}\"\n")
        set(_target "${_summitForwardingDir}/${_name}")
        if (EXISTS "${_target}")
            file(READ "${_target}" _existing)
        else ()
            set(_existing "")
        endif ()
        if (NOT _existing STREQUAL _forward)
            file(WRITE "${_target}" "${_forward}")
        endif ()
    endforeach ()
    list(APPEND WebKit_PRIVATE_INCLUDE_DIRECTORIES
        "${WEBKIT_DIR}/UIProcess/Extensions/wpe"
        "${_summitForwardingDir}"
    )
endif ()
