/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */

// The enum objects and constants of the extension namespaces, as Chrome
// (chrome-types, no-browser.d.ts) and Firefox (its schemas) define them.
// Extensions read them unconditionally, often at the top level of a module or
// service worker: one that is missing throws and stops the worker from
// starting (tabGroups.Color stopped Claude in Chrome, 7a03f13). Where the two
// browsers differ, an enum has the values of both (values from chrome-types
// 0.1.468 and Firefox 140's schemas).
#include "config.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "WebExtensionAPIEnumsSummit.h"

#include "WebExtensionPackageFamilyHaiku.h"
#include "WebExtensionAPIBookmarksHaiku.h"
#include "WebExtensionAPICookies.h"
#include "WebExtensionAPIDebuggerHaiku.h"
#include "WebExtensionAPIDeclarativeNetRequest.h"
#include "WebExtensionAPIDownloads.h"
#include "WebExtensionAPIExtension.h"
#include "WebExtensionAPIExtensionTypes.h"
#include "WebExtensionAPIHistory.h"
#include "WebExtensionAPIIdle.h"
#include "WebExtensionAPIManagement.h"
#include "WebExtensionAPIMenus.h"
#include "WebExtensionAPINotificationsHaiku.h"
#include "WebExtensionAPIPrivacy.h"
#include "WebExtensionAPIProxy.h"
#include "WebExtensionAPIRuntime.h"
#include "WebExtensionAPIScripting.h"
#include "WebExtensionAPISearch.h"
#include "WebExtensionAPISidebarActionHaiku.h"
#include "WebExtensionAPIStorage.h"
#include "WebExtensionAPITabs.h"
#include "WebExtensionAPITypes.h"
#include "WebExtensionAPIUserScripts.h"
#include "WebExtensionAPIWebNavigation.h"
#include "WebExtensionAPIWebRequest.h"
#include "WebExtensionAPIWindows.h"
#include <wtf/ASCIICType.h>
#include <wtf/text/StringBuilder.h>

namespace WebKit {

String webExtensionEnumKey(StringView value)
{
    // Chrome's GetJSEnumEntryName (extensions/renderer/bindings/api_binding.cc):
    // "per-origin" is PER_ORIGIN, "allowlistedByPolicy" ALLOWLISTED_BY_POLICY.
    if (value.isEmpty())
        return "EMPTY"_s;
    StringBuilder key;
    if (isASCIIDigit(value[0]))
        key.append('_');
    for (unsigned i = 0; i < value.length(); ++i) {
        auto character = value[i];
        if (i && isASCIILower(value[i - 1]) && isASCIIUpper(character)) {
            key.append('_');
            key.append(character);
        } else if (character == '-')
            key.append('_');
        else
            key.append(toASCIIUpper(character));
    }
    return key.toString();
}

Ref<JSON::Object> webExtensionEnumObject(std::initializer_list<ASCIILiteral> values)
{
    Ref object = JSON::Object::create();
    for (auto value : values)
        object->setString(webExtensionEnumKey(StringView { value }), String { value });
    return object;
}

// tabs
RefPtr<JSON::Object> WebExtensionAPITabs::enumTabStatus()
{
    return webExtensionEnumObject({ "unloaded"_s, "loading"_s, "complete"_s });
}

RefPtr<JSON::Object> WebExtensionAPITabs::enumMutedInfoReason()
{
    return webExtensionEnumObject({ "user"_s, "capture"_s, "extension"_s });
}

RefPtr<JSON::Object> WebExtensionAPITabs::enumZoomSettingsMode()
{
    return webExtensionEnumObject({ "automatic"_s, "manual"_s, "disabled"_s });
}

RefPtr<JSON::Object> WebExtensionAPITabs::enumZoomSettingsScope()
{
    return webExtensionEnumObject({ "per-origin"_s, "per-tab"_s });
}

RefPtr<JSON::Object> WebExtensionAPITabs::enumWindowType()
{
    return webExtensionEnumObject({ "normal"_s, "popup"_s, "panel"_s, "app"_s, "devtools"_s });
}

double WebExtensionAPITabs::constantTabIndexNone() const
{
    return -1;
}

double WebExtensionAPITabs::constantSplitViewIdNone() const
{
    return -1;
}

double WebExtensionAPITabs::constantMaxCaptureVisibleTabCallsPerSecond() const
{
    return 2;
}

// windows
RefPtr<JSON::Object> WebExtensionAPIWindows::enumWindowType()
{
    return webExtensionEnumObject({ "normal"_s, "popup"_s, "panel"_s, "app"_s, "devtools"_s });
}

RefPtr<JSON::Object> WebExtensionAPIWindows::enumWindowState()
{
    return webExtensionEnumObject({ "normal"_s, "minimized"_s, "maximized"_s, "fullscreen"_s, "docked"_s });
}

RefPtr<JSON::Object> WebExtensionAPIWindows::enumCreateType()
{
    return webExtensionEnumObject({ "normal"_s, "popup"_s, "panel"_s, "detached_panel"_s });
}

// menus/contextMenus
RefPtr<JSON::Object> WebExtensionAPIMenus::enumContextType()
{
    return webExtensionEnumObject({ "all"_s, "page"_s, "frame"_s, "selection"_s, "link"_s, "editable"_s, "image"_s, "video"_s, "audio"_s, "launcher"_s, "browser_action"_s, "page_action"_s, "action"_s, "tab"_s, "bookmark"_s, "password"_s, "tools_menu"_s });
}

RefPtr<JSON::Object> WebExtensionAPIMenus::enumItemType()
{
    return webExtensionEnumObject({ "normal"_s, "checkbox"_s, "radio"_s, "separator"_s });
}

// cookies
RefPtr<JSON::Object> WebExtensionAPICookies::enumSameSiteStatus()
{
    return webExtensionEnumObject({ "no_restriction"_s, "lax"_s, "strict"_s, "unspecified"_s });
}

RefPtr<JSON::Object> WebExtensionAPICookies::enumOnChangedCause()
{
    return webExtensionEnumObject({ "evicted"_s, "expired"_s, "explicit"_s, "expired_overwrite"_s, "overwrite"_s });
}

// downloads
RefPtr<JSON::Object> WebExtensionAPIDownloads::enumState()
{
    return webExtensionEnumObject({ "in_progress"_s, "interrupted"_s, "complete"_s });
}

RefPtr<JSON::Object> WebExtensionAPIDownloads::enumDangerType()
{
    return webExtensionEnumObject({ "file"_s, "url"_s, "content"_s, "uncommon"_s, "host"_s, "unwanted"_s, "safe"_s, "accepted"_s, "allowlistedByPolicy"_s, "asyncScanning"_s, "asyncLocalPasswordScanning"_s, "passwordProtected"_s, "blockedTooLarge"_s, "sensitiveContentWarning"_s, "sensitiveContentBlock"_s, "deepScannedFailed"_s, "deepScannedSafe"_s, "deepScannedOpenedDangerous"_s, "promptForScanning"_s, "promptForLocalPasswordScanning"_s, "accountCompromise"_s, "blockedScanFailed"_s, "forceSaveToGdrive"_s, "forceSaveToOnedrive"_s });
}

RefPtr<JSON::Object> WebExtensionAPIDownloads::enumInterruptReason()
{
    return webExtensionEnumObject({ "FILE_FAILED"_s, "FILE_ACCESS_DENIED"_s, "FILE_NO_SPACE"_s, "FILE_NAME_TOO_LONG"_s, "FILE_TOO_LARGE"_s, "FILE_VIRUS_INFECTED"_s, "FILE_TRANSIENT_ERROR"_s, "FILE_BLOCKED"_s, "FILE_SECURITY_CHECK_FAILED"_s, "FILE_TOO_SHORT"_s, "FILE_HASH_MISMATCH"_s, "FILE_SAME_AS_SOURCE"_s, "NETWORK_FAILED"_s, "NETWORK_TIMEOUT"_s, "NETWORK_DISCONNECTED"_s, "NETWORK_SERVER_DOWN"_s, "NETWORK_INVALID_REQUEST"_s, "SERVER_FAILED"_s, "SERVER_NO_RANGE"_s, "SERVER_BAD_CONTENT"_s, "SERVER_UNAUTHORIZED"_s, "SERVER_CERT_PROBLEM"_s, "SERVER_FORBIDDEN"_s, "SERVER_UNREACHABLE"_s, "SERVER_CONTENT_LENGTH_MISMATCH"_s, "SERVER_CROSS_ORIGIN_REDIRECT"_s, "USER_CANCELED"_s, "USER_SHUTDOWN"_s, "CRASH"_s });
}

RefPtr<JSON::Object> WebExtensionAPIDownloads::enumFilenameConflictAction()
{
    return webExtensionEnumObject({ "uniquify"_s, "overwrite"_s, "prompt"_s });
}

RefPtr<JSON::Object> WebExtensionAPIDownloads::enumHttpMethod()
{
    return webExtensionEnumObject({ "GET"_s, "POST"_s });
}

// history
RefPtr<JSON::Object> WebExtensionAPIHistory::enumTransitionType()
{
    return webExtensionEnumObject({ "link"_s, "typed"_s, "auto_bookmark"_s, "auto_subframe"_s, "manual_subframe"_s, "generated"_s, "auto_toplevel"_s, "form_submit"_s, "reload"_s, "keyword"_s, "keyword_generated"_s });
}

// webNavigation
RefPtr<JSON::Object> WebExtensionAPIWebNavigation::enumTransitionType()
{
    return webExtensionEnumObject({ "link"_s, "typed"_s, "auto_bookmark"_s, "auto_subframe"_s, "manual_subframe"_s, "generated"_s, "start_page"_s, "form_submit"_s, "reload"_s, "keyword"_s, "keyword_generated"_s });
}

RefPtr<JSON::Object> WebExtensionAPIWebNavigation::enumTransitionQualifier()
{
    return webExtensionEnumObject({ "client_redirect"_s, "server_redirect"_s, "forward_back"_s, "from_address_bar"_s });
}

// notifications
RefPtr<JSON::Object> WebExtensionAPINotificationsHaiku::enumTemplateType()
{
    return webExtensionEnumObject({ "basic"_s, "image"_s, "list"_s, "progress"_s });
}

RefPtr<JSON::Object> WebExtensionAPINotificationsHaiku::enumPermissionLevel()
{
    return webExtensionEnumObject({ "granted"_s, "denied"_s });
}

// bookmarks
RefPtr<JSON::Object> WebExtensionAPIBookmarksHaiku::enumFolderType()
{
    return webExtensionEnumObject({ "bookmarks-bar"_s, "other"_s, "mobile"_s, "managed"_s });
}

RefPtr<JSON::Object> WebExtensionAPIBookmarksHaiku::enumBookmarkTreeNodeUnmodifiable()
{
    return webExtensionEnumObject({ "managed"_s });
}

RefPtr<JSON::Object> WebExtensionAPIBookmarksHaiku::enumBookmarkTreeNodeType()
{
    return webExtensionEnumObject({ "bookmark"_s, "folder"_s, "separator"_s });
}

String WebExtensionAPIBookmarksHaiku::constantRootNodeId() const
{
    return "0"_s;
}

double WebExtensionAPIBookmarksHaiku::constantMaxWriteOperationsPerHour() const
{
    return 1000000;
}

double WebExtensionAPIBookmarksHaiku::constantMaxSustainedWriteOperationsPerMinute() const
{
    return 1000000;
}

// management
RefPtr<JSON::Object> WebExtensionAPIManagement::enumExtensionType()
{
    return webExtensionEnumObject({ "extension"_s, "hosted_app"_s, "packaged_app"_s, "legacy_packaged_app"_s, "theme"_s, "login_screen_extension"_s });
}

RefPtr<JSON::Object> WebExtensionAPIManagement::enumExtensionInstallType()
{
    return webExtensionEnumObject({ "admin"_s, "development"_s, "normal"_s, "sideload"_s, "other"_s });
}

RefPtr<JSON::Object> WebExtensionAPIManagement::enumExtensionDisabledReason()
{
    return webExtensionEnumObject({ "unknown"_s, "permissions_increase"_s });
}

RefPtr<JSON::Object> WebExtensionAPIManagement::enumLaunchType()
{
    return webExtensionEnumObject({ "OPEN_AS_REGULAR_TAB"_s, "OPEN_AS_PINNED_TAB"_s, "OPEN_AS_WINDOW"_s, "OPEN_FULL_SCREEN"_s });
}

// idle
RefPtr<JSON::Object> WebExtensionAPIIdle::enumIdleState()
{
    return webExtensionEnumObject({ "active"_s, "idle"_s, "locked"_s });
}

// storage
RefPtr<JSON::Object> WebExtensionAPIStorage::enumAccessLevel()
{
    return webExtensionEnumObject({ "TRUSTED_CONTEXTS"_s, "TRUSTED_AND_UNTRUSTED_CONTEXTS"_s });
}

// extension
RefPtr<JSON::Object> WebExtensionAPIExtension::enumViewType()
{
    return webExtensionEnumObject({ "tab"_s, "popup"_s, "sidebar"_s });
}

// scripting
RefPtr<JSON::Object> WebExtensionAPIScripting::enumStyleOrigin()
{
    return webExtensionEnumObject({ "AUTHOR"_s, "USER"_s });
}

// userScripts
RefPtr<JSON::Object> WebExtensionAPIUserScripts::enumExecutionWorld()
{
    return webExtensionEnumObject({ "MAIN"_s, "USER_SCRIPT"_s });
}

// search
RefPtr<JSON::Object> WebExtensionAPISearch::enumDisposition()
{
    return webExtensionEnumObject({ "CURRENT_TAB"_s, "NEW_TAB"_s, "NEW_WINDOW"_s });
}

// sidePanel/sidebarAction
RefPtr<JSON::Object> WebExtensionAPISidebarActionHaiku::enumSide()
{
    return webExtensionEnumObject({ "left"_s, "right"_s });
}

// privacy
RefPtr<JSON::Object> WebExtensionAPIPrivacy::enumIPHandlingPolicy()
{
    return webExtensionEnumObject({ "default"_s, "default_public_and_private_interfaces"_s, "default_public_interface_only"_s, "disable_non_proxied_udp"_s, "proxy_only"_s });
}

// proxy
RefPtr<JSON::Object> WebExtensionAPIProxy::enumMode()
{
    return webExtensionEnumObject({ "direct"_s, "auto_detect"_s, "pac_script"_s, "fixed_servers"_s, "system"_s });
}

RefPtr<JSON::Object> WebExtensionAPIProxy::enumScheme()
{
    return webExtensionEnumObject({ "http"_s, "https"_s, "quic"_s, "socks4"_s, "socks5"_s });
}

// debugger
RefPtr<JSON::Object> WebExtensionAPIDebuggerHaiku::enumTargetInfoType()
{
    return webExtensionEnumObject({ "page"_s, "background_page"_s, "worker"_s, "other"_s });
}

RefPtr<JSON::Object> WebExtensionAPIDebuggerHaiku::enumDetachReason()
{
    return webExtensionEnumObject({ "target_closed"_s, "canceled_by_user"_s });
}

// runtime
RefPtr<JSON::Object> WebExtensionAPIRuntime::enumRequestUpdateCheckStatus()
{
    return webExtensionEnumObject({ "throttled"_s, "no_update"_s, "update_available"_s });
}

RefPtr<JSON::Object> WebExtensionAPIRuntime::enumPlatformNaclArch()
{
    return webExtensionEnumObject({ "arm"_s, "x86-32"_s, "x86-64"_s, "mips"_s, "mips64"_s });
}

RefPtr<JSON::Object> WebExtensionAPIRuntime::enumOnLoadedReason()
{
    return webExtensionEnumObject({ "install"_s, "update"_s, "browser_update"_s, "enable"_s, "startup"_s, "reload"_s });
}

RefPtr<JSON::Object> WebExtensionAPIRuntime::enumOnPerformanceWarningCategory()
{
    return webExtensionEnumObject({ "content_script"_s });
}

RefPtr<JSON::Object> WebExtensionAPIRuntime::enumOnPerformanceWarningSeverity()
{
    return webExtensionEnumObject({ "low"_s, "medium"_s, "high"_s });
}

// webRequest
RefPtr<JSON::Object> WebExtensionAPIWebRequest::enumIgnoredActionType()
{
    return webExtensionEnumObject({ "redirect"_s, "request_headers"_s, "response_headers"_s, "auth_credentials"_s });
}

double WebExtensionAPIWebRequest::constantMaxHandlerBehaviorChangedCallsPer10Minutes() const
{
    return 20;
}

// declarativeNetRequest
RefPtr<JSON::Object> WebExtensionAPIDeclarativeNetRequest::enumRuleConditionKeys()
{
    return webExtensionEnumObject({ "urlFilter"_s, "regexFilter"_s, "isUrlFilterCaseSensitive"_s, "initiatorDomains"_s, "excludedInitiatorDomains"_s, "requestDomains"_s, "excludedRequestDomains"_s, "topDomains"_s, "excludedTopDomains"_s, "domains"_s, "excludedDomains"_s, "resourceTypes"_s, "excludedResourceTypes"_s, "requestMethods"_s, "excludedRequestMethods"_s, "domainType"_s, "tabIds"_s, "excludedTabIds"_s, "responseHeaders"_s, "excludedResponseHeaders"_s });
}

double WebExtensionAPIDeclarativeNetRequest::constantMaxNumberOfUnsafeDynamicRules() const
{
    return 5000;
}

double WebExtensionAPIDeclarativeNetRequest::constantMaxNumberOfUnsafeSessionRules() const
{
    return 5000;
}

double WebExtensionAPIDeclarativeNetRequest::constantGetmatchedrulesQuotaInterval() const
{
    return 10;
}

double WebExtensionAPIDeclarativeNetRequest::constantMaxGetmatchedrulesCallsPerInterval() const
{
    return 20;
}

double WebExtensionAPIDeclarativeNetRequest::constantMaxNumberOfDisabledStaticRules() const
{
    return 5000;
}

double WebExtensionAPIDeclarativeNetRequest::maxNumberOfSessionRules() const
{
    // Chrome's limit is 5000 session rules; the engine accepts as many session
    // rules as dynamic ones (webExtensionDeclarativeNetRequestMaximumNumberOfDynamicAndSessionRules).
    // A Chrome package sizes its session rules by Chrome's number; another
    // package is told the engine's, so that no rule the engine would accept is
    // left out by the extension.
    if (webExtensionPackageFamily(extensionContext().uniqueIdentifier()) == WebExtensionPackageFamily::Chrome)
        return 5000;
    return webExtensionDeclarativeNetRequestMaximumNumberOfDynamicAndSessionRules;
}

// extensionTypes (RunAt, CSSOrigin, ImageFormat and ExecutionWorld are upstream's, in WebExtensionAPIExtensionTypes.cpp)
RefPtr<JSON::Object> WebExtensionAPIExtensionTypes::enumFrameType()
{
    return webExtensionEnumObject({ "outermost_frame"_s, "fenced_frame"_s, "sub_frame"_s });
}

RefPtr<JSON::Object> WebExtensionAPIExtensionTypes::enumDocumentLifecycle()
{
    return webExtensionEnumObject({ "prerender"_s, "active"_s, "cached"_s, "pending_deletion"_s });
}

// types
RefPtr<JSON::Object> WebExtensionAPITypes::enumChromeSettingScope()
{
    return webExtensionEnumObject({ "regular"_s, "regular_only"_s, "incognito_persistent"_s, "incognito_session_only"_s });
}

RefPtr<JSON::Object> WebExtensionAPITypes::enumSettingScope()
{
    return webExtensionEnumObject({ "regular"_s, "regular_only"_s, "incognito_persistent"_s, "incognito_session_only"_s });
}

RefPtr<JSON::Object> WebExtensionAPITypes::enumLevelOfControl()
{
    return webExtensionEnumObject({ "not_controllable"_s, "controlled_by_other_extensions"_s, "controllable_by_this_extension"_s, "controlled_by_this_extension"_s });
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
