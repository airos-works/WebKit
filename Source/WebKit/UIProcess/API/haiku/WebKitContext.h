/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#pragma once

#include "WKBase.h"
#include "WebKitExtensionPermission.h"
#include <Messenger.h>
#include <SupportDefs.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class BWebKitView;
class BRect;

// A main-frame navigation the host may replace before its request is sent
// (BWebKitContext::SetNavigationFilter; Summit #324, #326).
struct BWebKitNavigationFilterRequest {
    // Where the navigation goes.
    const char* url;
    // The page it comes from (the frame that started it, else the tab's
    // page), or for a server redirect the address that redirected; "" for a
    // load the browser started without a page (typed, opened from another
    // application, a new tab).
    const char* sourceURL;
    // A server redirect of the navigation.
    bool redirect;
    // The browser started it (address field, bookmark, another application).
    bool browserInitiated;
    // A click or key press started it (the gesture survives redirects).
    bool userGesture;
    // The tab (its BWebKitView's messenger).
    BMessenger view;
    // A form submission (any method): reported so the host knows the user
    // acted on the source page; it cannot be replaced.
    bool formSubmission = false;
};

class BWebKitNavigationFilter {
public:
    virtual ~BWebKitNavigationFilter() = default;
    // Called on the application thread before a main-frame GET navigation
    // over http(s) that is not a form submission, reload or history step is
    // sent (and for each server redirect of one), and for form submissions
    // (formSubmission, never replaced). Return true with url set
    // to load that address instead: the navigation is dropped, its request
    // never sent, and url is loaded in the tab. Pages of WebDriver sessions
    // are never filtered.
    virtual bool FilterNavigation(const BWebKitNavigationFilterRequest&, std::string& url) = 0;
};

namespace WebKit { class WebViewContextHaiku; }

// Download notifications contain identifier (uint64), url/path/filename (strings),
// current_size (uint64), expected_size (int64; -1 means unknown), and an optional
// originating view messenger. FINISHED also contains result (uint32), error
// (int32), error_domain/error_description (strings). There is one terminal event
// per registered download. The listener must outlive its pending downloads.
// STARTED registers the operation; path may remain empty until PROGRESS reports
// that the NetworkProcess has created the destination. FINISHED always carries
// the final counters, including transfers too short for a progress update.
// Once the server has answered, notifications also contain request_url (the
// address first asked for, before redirects), validator (string: the strong
// ETag, else Last-Modified, for ResumeDownload; empty when the server gave
// neither) and accepts_ranges (bool: the server can send part of the file).
// A resumed download (ResumeDownload) has its path from STARTED on and
// resumed_from (uint64): the bytes the server agreed to continue after (0 when
// it sent the whole file again, restarted then being true). FINISHED says
// with partial (bool) whether an incomplete file was kept at path: always
// after pausing, after a failure when SetKeepFailedDownloads is on.
enum : uint32 {
    B_WEBKIT_DOWNLOAD_STARTED = 'wdst',
    B_WEBKIT_DOWNLOAD_PROGRESS = 'wdpr',
    B_WEBKIT_DOWNLOAD_FINISHED = 'wdfn',
    // A download that asks where to save it (an extension's downloads.download
    // with saveAs, or conflictAction "prompt" when the file exists), before
    // it writes anything: identifier (uint64), suggested_filename and
    // directory (strings), url and view (messenger) when known. Answer with
    // SetDownloadDestination; the transfer waits until then.
    B_WEBKIT_DOWNLOAD_DESTINATION = 'wdds',
    B_WEBKIT_BROWSER_WINDOW_UPDATED = 'wbwu',
    B_WEBKIT_EXTENSION_PACKAGE_PREPARED = 'wepk',
    B_WEBKIT_EXTENSION_PACKAGE_DISCARDED = 'wepd',
    B_WEBKIT_EXTENSION_LOADED = 'weld',
    B_WEBKIT_EXTENSION_UNLOADED = 'weul',
    B_WEBKIT_EXTENSION_ACTIONS_CHANGED = 'weac',
    B_WEBKIT_EXTENSION_ACTIONS = 'weas',
    B_WEBKIT_EXTENSION_ACTION_ACTIVATED = 'weaa',
    B_WEBKIT_EXTENSION_COMMANDS = 'weco',
    B_WEBKIT_EXTENSION_DATA_REMOVED = 'wedr',
    B_WEBKIT_EXTENSION_MENU = 'wemn'
};
enum : uint32 {
    B_WEBKIT_DOWNLOAD_SUCCEEDED,
    B_WEBKIT_DOWNLOAD_FAILED,
    B_WEBKIT_DOWNLOAD_CANCELLED,
    B_WEBKIT_DOWNLOAD_PAUSED
};

// Browser commands ask the host to change its own tab and window model for a
// loaded extension (tabs.create/update/remove/reload, windows.create/update/
// remove). The engine never opens, closes, selects or navigates a host tab by
// itself. COMMAND contains identifier (uint64), command (uint32, below),
// deadline (int64, system_time microseconds) and extension_identifier/
// extension_name strings. Tabs are named by the "view" messenger of their
// BWebKitView plus a parallel page_identifier (uint64); windows by the "window"
// messenger given to SetBrowserWindowTabs plus window_identifier (uint64).
//   OPEN_TAB       optional url (absent: the host's new-tab page), active (bool),
//                  index (int32, -1 appends), optional window/window_identifier
//                  (absent: host's choice), optional opener view/page, optional
//                  reader (bool, Firefox's openInReaderMode: show the page in
//                  Reader view when it has an article), optional container
//                  (uint32, Firefox's cookieStoreId: open the tab in that
//                  container, BWebKitContext(profile, container); absent:
//                  the profile's own store), optional discarded (bool) and
//                  title: open the tab unloaded (it loads when selected),
//                  showing title until then (Firefox's tabs.create).
//   CLOSE_TABS     repeated view/page_identifier and parallel window entries.
//                  Succeeds only when every named tab was closed; a user who
//                  keeps a tab open through beforeunload answers B_CANCELED.
//   ACTIVATE_TAB   view, window. Select the tab; do not raise the window.
//   NAVIGATE_TAB   view, url.       RELOAD_TAB  view, bypass_cache (bool).
//   GO_BACK / GO_FORWARD  view.
//   OPEN_WINDOW    repeated url (may be absent), repeated view for existing
//                  tabs to adopt (hosts may answer B_NOT_SUPPORTED), focused
//                  (bool: false leaves the focus where it is), type ("normal",
//                  or "popup": a window without tab strip and toolbar), state
//                  ("normal", "minimized", "maximized", "fullscreen"),
//                  private (bool: a private window, also from a normal
//                  profile for an extension allowed in private windows),
//                  optional left, top, width, height (double; NaN: host's
//                  choice), container (as OPEN_TAB), title_preface (string).
//   CLOSE_WINDOW / FOCUS_WINDOW  window, window_identifier.
//   SET_WINDOW_STATE  window, state ("normal", "minimized", "maximized",
//                  "fullscreen").
//   MOVE_TAB       view, window, index (int32; -1: after the last tab). Moves
//                  the tab within its own window, or with target_window
//                  (messenger) into that window at index; the host answers
//                  once the tab is there.
//   SET_ZOOM       view, window, zoom (double: 0.25..5, or 0 for the default).
//                  The host zooms the tab as its own zoom commands would.
//   DISCARD_TAB    optional view and window (absent: the host chooses its
//                  least recently used background tab). The host unloads the
//                  tab's page into a new, unloaded view that loads when the
//                  tab is selected, reports it with SetBrowserTabDiscarded and
//                  answers with that view; B_NOT_ALLOWED with an error when
//                  the tab cannot be unloaded (it is shown, plays sound...).
//   SET_READER     view, window, active (bool). The host shows the tab's page
//                  in Reader view or leaves it, reporting the change with
//                  SetBrowserTabReader; B_NOT_ALLOWED with an error when it
//                  cannot (no article, or not the shown tab).
//   SIDEBAR        method, arguments (a JSON object), optional window, for
//                  sidebarAction: "open", "close", "toggle" (the extension's
//                  sidebar in the window, answer null), "isOpen" (true or
//                  false), "setPanel" {panel (absolute URL, or null for the
//                  default)}, "getPanel" (the URL), "setTitle" {title (null:
//                  the default)}, "getTitle" (the title).
//   DEVTOOLS       method, arguments (a JSON object), tools (uint64: the
//                  developer tools window, CreateExtensionDevToolsPages),
//                  view (the inspected tab), for an extension's devtools pages:
//                  "panels.create" {title, url, iconURL?, panel (uint64, also
//                  a field)}: add a panel to the tools window showing the
//                  page made with CreateExtensionDevToolsPanel(panel), answer
//                  null; "inspectedWindow.eval" {expression, frameURL?}: run
//                  it in the inspected page as its console would, answer
//                  {"result": value} or {"exceptionInfo": {isException or
//                  isError, value or code/description}}; "network.getHAR":
//                  answer the HAR log ({version, creator, entries, pages});
//                  "panels.openResource" {url, lineNumber, columnNumber}:
//                  show it in the Sources panel, answer {} or {isError, code,
//                  description}.
//   DOWNLOADS_UI   enabled (bool), for downloads.setUiOptions: whether the
//                  browser shows its own download UI (a download manager
//                  extension turns it off). Kept per extension (its
//                  extension_identifier) while it is loaded. Answer null.
//                  WPE embedders also get it with icon_path and size (int32,
//                  16 or 32) instead of enabled, for downloads.getFileIcon:
//                  answer {"dataURL": "data:image/png;base64,..."} with the
//                  desktop's icon for that file, or "" when there is none.
//   DETECT_LANGUAGE  text (UTF-8), for i18n.detectLanguage and tabs.detectLanguage
//                  on a page that declares no language. Answer with JSON
//                  {isReliable, languages: [{language, percentage}]}, at most
//                  three, most of the text first (none when unknown).
//   SET_PINNED     view, window, pinned (bool). The host pins or unpins the
//                  tab and reports it with SetBrowserTabPinned.
//   SET_WINDOW_FRAME  window, left, top, width, height (double; NaN keeps
//                  that member). The host moves or resizes the window and
//                  reports the result with SetBrowserWindowFrame.
//   HISTORY        method, arguments (a JSON object), for chrome.history:
//                  "search" {text, startTime?, endTime?, maxResults?} and
//                  "getVisits" {url} answer with RespondToBrowserCommandWithData
//                  and a JSON array of HistoryItem / VisitItem objects (times
//                  in milliseconds since the epoch); "addUrl" {url, title?,
//                  visitTime?}, "deleteUrl" {url}, "deleteRange" {startTime,
//                  endTime} and "deleteAll" {} answer with null. Report the
//                  changes with NotifyHistoryChanged. "topSites" {limit?,
//                  onePerDomain?, includeFavicon?} (chrome.topSites and
//                  Firefox's) answers with a JSON array of the most visited
//                  pages, {url, title, favicon?}.
//   BOOKMARKS      method, arguments (a JSON object), for chrome.bookmarks.
//                  Identifiers are decimal strings; "0" is the root, whose
//                  children are the browser's top-level folders. "get" {ids},
//                  "getChildren" {id}, "getRecent" {numberOfItems},
//                  "getTree" {}, "getSubTree" {id} and "search" {query?,
//                  url?, title?} answer with a JSON array of BookmarkTreeNode
//                  objects; "create" {parentId?, index?, title?, url?},
//                  "move" {id, parentId?, index?} and "update" {id, title?,
//                  url?} with the node; "remove" {id} and "removeTree" {id}
//                  with null. Report every change, including the user's own,
//                  with NotifyBookmarksChanged.
//   SEARCH         method, arguments (a JSON object), optional view (the tab
//                  named by tabId), for chrome.search and Firefox's search:
//                  "query" and "search" {text, engine?, disposition?
//                  ("CURRENT_TAB", "NEW_TAB" or "NEW_WINDOW")} search with
//                  the engine (default: the browser's), in the view or the
//                  active tab, and answer with null; "get" {} answers with a
//                  JSON array of {name, isDefault, alias?, favIconUrl?}.
//   BROWSING_DATA  method, arguments (a JSON object), for chrome.browsingData:
//                  "remove" {since (milliseconds since the epoch, 0: all
//                  time), hosts? or excludeHosts? (only / all but those
//                  sites), types (Chrome's DataTypeSet names: "cookies",
//                  "cache", "localStorage", "history", ...)} removes that
//                  data of normal (not private) browsing and answers with
//                  null; "settings" {} answers with Chrome's
//                  {options, dataToRemove, dataRemovalPermitted}.
//   TAB_GROUPS     method, arguments (a JSON object), repeated view (tabs),
//                  optional window, for the tab groups of tabs.group(),
//                  tabs.ungroup() and tabGroups (BWebKitTabGroup). "group"
//                  {groupId?}: put the views (all in this window) into that
//                  group, or into a new group of the window (window, else
//                  the views' window), answer {"groupId": id}; "ungroup" {}:
//                  take the views out of their groups, answer null;
//                  "update" {groupId, title?, color?, collapsed?}: change the
//                  group, answer null; "move" {groupId, index} (index -1:
//                  the end): move the group's tabs together, to window if it
//                  names another window, answer null. Report the result with
//                  SetBrowserWindowTabs and SetBrowserWindowTabGroups before
//                  answering (RespondToBrowserCommandWithData). Pinned tabs
//                  are unpinned when grouped, as in Chrome.
//   SESSIONS       method, arguments (a JSON object), for chrome.sessions:
//                  "getRecentlyClosed" {maxResults} answers with a JSON array
//                  of Session objects, newest first ({lastModified (seconds),
//                  tab or window}, each tab and window with its sessionId,
//                  a decimal string); "restore" {sessionId?} reopens that one
//                  (absent: the newest) and answers with its Session;
//                  "forget" {sessionId, window (bool)} answers with null.
//                  Report changes to the list with NotifySessionsChanged.
//   TABS           method, arguments (a JSON object), repeated view (tabs)
//                  and optional window, for what extensions ask of tabs and
//                  windows beyond the commands above. Answer every method with
//                  RespondToBrowserCommandWithData (null unless said):
//                  "hide" {}: take the views out of the tab strip (Firefox's
//                  tabs.hide; not the shown tab or a pinned one, nor one that
//                  captures), report them hidden with SetBrowserTabProperties,
//                  answer {"hidden": [indexes of the views hidden]};
//                  "show" {}: put them back in the strip;
//                  "autoDiscardable" {value}: whether the browser may unload
//                  the view by itself when memory is low;
//                  "successors" {}: with a parallel repeated "successor"
//                  messenger (invalid: none), the tab each view selects when it
//                  closes while shown (Firefox's successorTabId);
//                  "zoomSettings" {mode ("automatic", "manual", "disabled"),
//                  scope ("per-origin", "per-tab")}: how the view zooms
//                  (manual: zoom commands only report onZoomChange);
//                  "print" {}, "printPreview" {}: print the view as the File
//                  menu's Print does; "saveAsPDF" {pageSettings}: ask where to
//                  save the view as PDF, answer {"status": "saved",
//                  "replaced", "canceled", "not_saved" or "not_replaced"};
//                  "split" {}: tile the two views (Chrome's tabs.createSplit),
//                  answer {"splitViewId": id}; "unsplit" {splitViewId}: end
//                  that tiling;
//                  "titlePreface" {value}: put value before the window's title
//                  (Firefox's titlePreface; empty removes it);
//                  "unfocus" {}: give the focus to another window
//                  (windows.update({focused: false}));
//                  "sessionValue" {key, value (JSON text, or null to remove)}:
//                  keep an extension's sessions.setTabValue (with a view) or
//                  setWindowValue (with only window) with the session, and
//                  give them back after a restart with
//                  SetBrowserTabProperties / SetBrowserWindowProperties.
//   NAMESPACE      namespace, method, arguments (a JSON object), extension
//                  (unique identifier), extension_name: the namespaces the
//                  browser answers (#393-#395), with RespondToBrowserCommandWithData
//                  and JSON; B_NOT_SUPPORTED for what it does not have.
//                  readingList: "addEntry" {url, title, hasBeenRead},
//                  "removeEntry" {url}, "updateEntry" {url, title?,
//                  hasBeenRead?} answer null (B_ENTRY_NOT_FOUND, B_NAME_IN_USE
//                  for a duplicate URL), "query" {url?, title?, hasBeenRead?}
//                  a JSON array of {url, title, hasBeenRead, creationTime,
//                  lastUpdateTime} (milliseconds); report changes with
//                  NotifyExtensionEvent("readingList.onEntryAdded", [entry])
//                  (onEntryRemoved, onEntryUpdated). power: "requestKeepAwake"
//                  {level: "system" or "display"} keeps the screen on (no
//                  screen saver) until "releaseKeepAwake" {} from the same
//                  extension, or it unloads. system: "cpu.getInfo",
//                  "memory.getInfo", "storage.getInfo", "storage.ejectDevice"
//                  {id}, "storage.getAvailableCapacity" {id},
//                  "display.getInfo" {singleUnified?}, "display.getDisplayLayout"
//                  answer with chrome.system's objects. fontSettings:
//                  "getFontList" [{fontId, displayName}], "getFont"
//                  {genericFamily, script?} {fontId}, "setFont" {genericFamily,
//                  script?, fontId}, "clearFont", and "get"/"set"/"clear"
//                  DefaultFontSize, DefaultFixedFontSize, MinimumFontSize
//                  ({pixelSize}). browserSettings: "get" {setting (Firefox's
//                  name, e.g. "newTabPageOverride", "colorManagement.mode")}
//                  {value}, "set" {setting, details: {value}} and "clear"
//                  {setting} true when it changed. contentSettings: "get"
//                  {setting (Chrome's name), details: {primaryUrl,
//                  secondaryUrl?, incognito?}} {setting}, "set" {setting,
//                  details: {primaryPattern, setting, scope?}} and "clear"
//                  {setting, details: {scope?}} null. Answers about a setting
//                  (fontSettings', browserSettings') may add "controller" (the
//                  identifier of the extension that set it, "" for none) and
//                  "controllable" (false: no extension may set it); the
//                  engine turns them into each extension's levelOfControl.
//                  Report changes with NotifyExtensionEvent.
//   FAVICON        page_url, size (pixels): the icon the browser shows for
//                  that page, for an extension with Chrome's favicon
//                  permission (chrome-extension://ID/_favicon/?pageUrl=);
//                  answer {"dataURL": "data:image/png;base64,..."}, or "" when
//                  the browser has none.
//   MANAGEMENT     method, arguments (a JSON object), for chrome.management
//                  and runtime's update and uninstall functions; the
//                  extension asking is extension_identifier. Each answers
//                  with JSON:
//                  "getAll" {} an array of ExtensionInfo (Chrome's: id, name,
//                  shortName, description, version, enabled, mayDisable,
//                  disabledReason?, type, installType ("development" for an
//                  unpacked folder, else "normal"), homepageUrl?, updateUrl?,
//                  optionsUrl, icons [{size, url}], permissions,
//                  hostPermissions); "get" {id} and "getSelf" {} one (or the
//                  B_ENTRY_NOT_FOUND error); "setEnabled" {id, enabled} null
//                  once done; "uninstall" {id, showConfirmDialog} and
//                  "uninstallSelf" {showConfirmDialog} null once removed (ask
//                  the user for another extension's removal, and for one's
//                  own when showConfirmDialog; a refusal is B_CANCELED);
//                  "getPermissionWarningsById" {id} and
//                  "getPermissionWarningsByManifest" {manifest} an array of
//                  the warning texts; "setUninstallURL" {url} null, opening
//                  url (http or https, empty: none) when the extension is
//                  removed; "requestUpdateCheck" {} {status: "update_available"
//                  (with version), "no_update" or "throttled"}. The engine
//                  checks the management permission for getAll, get,
//                  setEnabled, uninstall and getPermissionWarningsById.
//                  Report changes with NotifyExtensionsChanged.
//   EXTENSION_UI   method, arguments (a JSON object), optional view (a tab),
//                  for the browser's own parts extensions reach:
//                  "omnibox.setDefaultSuggestion" {description}: the text the
//                  address bar shows for the extension's keyword before its
//                  suggestions (Chrome's markup: <match>, <dim>, <url>);
//                  "omnibox.suggest" {request, suggestions: [{content,
//                  description, deletable?}]}: the suggestions for the input
//                  the browser reported with "omnibox.inputChanged" and that
//                  request (NotifyExtensionUIEvent); "theme.update" {theme
//                  (Firefox's theme object: colors, images, properties)} and
//                  "theme.reset" {}: an extension's theme for the browser's
//                  windows (the browser may only keep it; report the colours
//                  it shows with "theme.changed"); "openShortcutSettings" {}:
//                  show the extensions' keyboard shortcuts. Answer null
//                  (RespondToBrowserCommandWithData); B_NOT_SUPPORTED for a
//                  method the browser does not have.
// Answer every command exactly once with RespondToBrowserCommand, after the
// change is visible through SetBrowserWindowTabs. CANCELLED (identifier only)
// tells the host the engine stopped waiting: the deadline passed, the extension
// unloaded or the listener changed. A late answer is ignored. Unknown commands
// must be answered with B_NOT_SUPPORTED.
enum : uint32 {
    B_WEBKIT_BROWSER_COMMAND = 'wbcm',
    B_WEBKIT_BROWSER_COMMAND_CANCELLED = 'wbcc'
};
enum : uint32 {
    B_WEBKIT_BROWSER_OPEN_TAB = 1,
    B_WEBKIT_BROWSER_CLOSE_TABS,
    B_WEBKIT_BROWSER_ACTIVATE_TAB,
    B_WEBKIT_BROWSER_NAVIGATE_TAB,
    B_WEBKIT_BROWSER_RELOAD_TAB,
    B_WEBKIT_BROWSER_GO_BACK,
    B_WEBKIT_BROWSER_GO_FORWARD,
    B_WEBKIT_BROWSER_OPEN_WINDOW,
    B_WEBKIT_BROWSER_CLOSE_WINDOW,
    B_WEBKIT_BROWSER_FOCUS_WINDOW,
    B_WEBKIT_BROWSER_SET_WINDOW_STATE,
    B_WEBKIT_BROWSER_MOVE_TAB,
    B_WEBKIT_BROWSER_SET_ZOOM,
    B_WEBKIT_BROWSER_SET_PINNED,
    B_WEBKIT_BROWSER_SET_WINDOW_FRAME,
    B_WEBKIT_BROWSER_HISTORY,
    B_WEBKIT_BROWSER_BOOKMARKS,
    B_WEBKIT_BROWSER_SEARCH,
    B_WEBKIT_BROWSER_BROWSING_DATA,
    B_WEBKIT_BROWSER_SESSIONS,
    B_WEBKIT_BROWSER_DISCARD_TAB,
    B_WEBKIT_BROWSER_SET_READER,
    B_WEBKIT_BROWSER_DETECT_LANGUAGE,
    B_WEBKIT_BROWSER_SIDEBAR,
    B_WEBKIT_BROWSER_DOWNLOADS_UI,
    B_WEBKIT_BROWSER_DEVTOOLS,
    B_WEBKIT_BROWSER_TAB_GROUPS,
    B_WEBKIT_BROWSER_FAVICON,
    B_WEBKIT_BROWSER_MANAGEMENT,
    B_WEBKIT_BROWSER_TABS,
    B_WEBKIT_BROWSER_EXTENSION_UI,
    B_WEBKIT_BROWSER_NAMESPACE
};

// Site permissions: what pages may ask the user for, and the services that
// depend on the answer. All go to the listener set with SetPermissionListener.
//   PERMISSION_REQUESTED  identifier (uint64), permission ("notifications",
//                  "geolocation", "camera", "microphone", "camera-microphone"
//                  "screen", "usb", or "bluetooth"), origin ("scheme://host[:port]"), private
//                  (bool), view (the asking BWebKitView) when known. Answer
//                  once with RespondToPermissionRequest; origins with a saved
//                  decision (SetSitePermission) are answered without asking.
//                  "camera-microphone" asks for both at once; its answer is
//                  saved as "camera" and "microphone". "screen" (getDisplayMedia)
//                  is never saved: it carries repeated "device_id" and
//                  "device_label" strings, the screens that may be shared, and
//                  "audio" (bool: the page also asked for the sound, and the
//                  computer's sound can be shared with the screen); answer it
//                  with RespondToMediaPermissionRequest, the chosen id and
//                  whether the sound goes with it.
//                  "usb" and "bluetooth" also carry device_id/device_label
//                  choices; their grants last only for this browsing context.
//                  "storage-access": a frame of another site asks for its
//                  cookies under this page's site (requestStorageAccess(),
//                  after a click in it). Its origin is the site pair, "site
//                  embedded" (registrable domains, e.g. "news.example
//                  comments.example"), with "site" and "embedded" strings too.
//                  Saved like the others (SetSitePermission), the frame is
//                  answered without asking the next time it asks.
//   PERMISSION_CANCELLED identifier (uint64): close this request's prompt;
//                  its document was closed. Ignore any later answer.
//   NOTIFICATION_SHOW  identifier (uint64), title, body, tag, icon_url, lang,
//                  origin strings, rtl and silent bools, view when its page is
//                  known. Show it (BNotification); report a click with
//                  NotificationClicked and a dismissal with NotificationClosed.
//                  A notification with the tag of a shown one replaces it.
//   NOTIFICATION_CLOSE  identifier: the page closed it.
//   GEOLOCATION_START  high_accuracy (bool): pages are watching the position.
//                  Answer with SetGeolocationPosition (again whenever it
//                  changes) or GeolocationUnavailable. Sent again when the
//                  accuracy wanted changes.
//   GEOLOCATION_STOP   no page is watching any more.
enum : uint32 {
    B_WEBKIT_PERMISSION_REQUESTED = 'wprq',
    B_WEBKIT_PERMISSION_CANCELLED = 'wpcn',
    B_WEBKIT_NOTIFICATION_SHOW = 'wnsh',
    B_WEBKIT_NOTIFICATION_CLOSE = 'wncl',
    B_WEBKIT_GEOLOCATION_START = 'wgst',
    B_WEBKIT_GEOLOCATION_STOP = 'wgsp'
};

// Firefox's containers (contextualIdentities) of a persistent profile: each
// has its own cookies and site storage. CHANGED goes to the listener set with
// SetContainerListener after a container was created, changed or removed (by
// an extension), with event ("created", "updated", "removed") and container
// (uint32). Read the list again with GetContainers; close the tabs of a
// removed container (its data is being erased).
enum : uint32 {
    B_WEBKIT_CONTAINERS_CHANGED = 'wctc'
};

// A tab group of a browser window, as extensions see it (tabGroups.TabGroup).
struct BWebKitTabGroup {
    // Unique among the browser's groups (of every window), 1 or more.
    int32 identifier { 0 };
    std::string title;
    // Chrome's names: grey, blue, red, yellow, green, pink, purple, cyan, orange.
    std::string color;
    bool collapsed { false };
    // Its tabs, which are adjacent in the window, in their order.
    std::vector<BWebKitView*> views;
};

struct BWebKitContainer {
    // Extensions name it "firefox-container-<identifier>".
    uint32 identifier { 0 };
    std::string name;
    // Firefox's names: blue, turquoise, green, yellow, orange, red, pink,
    // purple, toolbar; rgb is that colour as 0xRRGGBB.
    std::string color;
    // fingerprint, briefcase, dollar, cart, circle, gift, vacation, food,
    // fruit, pet, tree, chill, fence.
    std::string icon;
    uint32 rgb { 0 };
};

struct BWebKitExtensionLoadOptions {
    enum class Purpose : uint32 { UserApproved, BrowserStartup, BrowserUpdate, ExtensionUpdate };
    std::string uniqueIdentifier;
    std::string expectedFingerprint;
    Purpose purpose { Purpose::UserApproved };
    std::vector<std::string> permissions;
    std::vector<std::string> origins;
    bool allowFileURLs { false };
    bool allowPrivateBrowsing { false };
    // Installed from a folder (Chrome's "unpacked"): alarms have no minimum
    // period, as in Chrome.
    bool unpacked { false };
};

// Stable host installation identity and precedence, independent of load order.
// Both values must be supplied together. The identifier changes on reinstall;
// order increases for later installations and is retained across disable/restart.
// The overload without metadata keeps its existing ABI and behavior.
struct BWebKitExtensionInstallation {
    std::string identifier;
    uint64 order { 0 };
};

// Create on the BApplication thread after BWebKitInitialize(). All views given
// this context share one website data store and process pool. A persistent
// profile path must be absolute; nullptr selects the application's default
// WebKit profile. A private context ignores the path and creates no directories.
class WK_EXPORT BWebKitContext final {
public:
    explicit BWebKitContext(const char* profilePath, bool privateBrowsing = false);
    // A private context whose pages the extensions of extensionHost serve:
    // one runtime of each extension (its background page, storage and
    // state) spans normal and private windows, as in other browsers. Only
    // extensions allowed in private browsing (allowPrivateBrowsing when
    // loaded, or SetExtensionPrivateAccess) see its pages, get them as tabs,
    // inject content into them or show actions for them. Extensions are
    // loaded into extensionHost, never into this context; submit its
    // windows with SetBrowserWindowTabs as usual. extensionHost must not be
    // private; this context keeps it alive.
    explicit BWebKitContext(const std::shared_ptr<BWebKitContext>& extensionHost);
    // The pages of one of profile's containers: they keep cookies and site
    // storage of their own (persistent, in the profile's Containers/<id>/);
    // everything else is profile's: its extensions (they see these pages as
    // tabs whose cookieStoreId is "firefox-container-<id>"), downloads, site
    // permissions, trusted certificates and their listeners. Configure those
    // on profile, not here. Views of profile and of its containers may be
    // tabs of one browser window: submit them with SetBrowserWindowTabs on
    // any of these contexts. Pages opened by a container page's
    // window.open() are of the same container (B_WEBKIT_NEW_PAGE_REQUESTED
    // names it). On the application thread; InitCheck() is B_BAD_VALUE when
    // profile is private or has no such container. profile is kept alive.
    BWebKitContext(const std::shared_ptr<BWebKitContext>& profile, uint32 container);
    ~BWebKitContext();
    BWebKitContext(const BWebKitContext&) = delete;
    BWebKitContext& operator=(const BWebKitContext&) = delete;

    status_t InitCheck() const;
    bool IsPrivate() const;
    // The container of this context's pages, 0 for none.
    uint32 Container() const;
    // The profile's containers in their order (of the profile, also when
    // asked of one of its containers). B_NOT_SUPPORTED for a private context
    // or when containers are turned off (SUMMIT_CONTAINERS=0). Any thread.
    status_t GetContainers(std::vector<BWebKitContainer>&) const;
    // Where B_WEBKIT_CONTAINERS_CHANGED goes; an invalid messenger stops it.
    // Any thread.
    status_t SetContainerListener(const BMessenger&);

    // Submit from the owning window looper while these views are alive. The
    // complete ordered list is applied on WebKit main after checking every
    // page belongs to this context. An empty list removes the window. A null
    // activeView records no active tab. Closed/missing/mixed-profile views
    // reject the whole update. Optional reply: identifier, error, and on
    // success window_identifier, tab_count and active_index (-1 for none).
    void SetBrowserWindowTabs(const BMessenger& window, const std::vector<BWebKitView*>&,
        BWebKitView* activeView, bool focused, const BMessenger& reply = BMessenger(), uint64 identifier = 0);
    // Whether a tab is pinned in the browser (extensions' Tab.pinned). Any
    // thread; a closed view is ignored.
    void SetBrowserTabPinned(BWebKitView*, bool pinned);
    // A window's tab groups, in the order of their tabs (an empty list: it has
    // none). Submit after SetBrowserWindowTabs, whenever a group or the tabs
    // in it change; extensions get tabGroups.onCreated, onUpdated, onMoved
    // and onRemoved, and tabs.onUpdated with groupId for tabs that joined or
    // left a group. Closed views are left out. From the window's looper.
    void SetBrowserWindowTabGroups(const BMessenger& window, const std::vector<BWebKitTabGroup>&);
    // Whether a tab's page is unloaded until it is selected (Tab.discarded):
    // a tab DISCARD_TAB replaced, or one of a restored session not yet shown,
    // and the address and title extensions see for it until then. Any
    // thread; a closed view is ignored.
    void SetBrowserTabDiscarded(BWebKitView*, bool discarded, const char* url = nullptr, const char* title = nullptr);
    // What extensions see of a tab that only the browser knows. Fields, each
    // optional: "hidden" (bool: Firefox's tabs.hide, the tab is not in the
    // strip), "attention" (bool: the tab wants the user, e.g. it shows a
    // dialog), "split_view" (int32: the tiling the tab is a tile of, -1 for
    // none: Chrome's splitViewId), "session_values" (string: the JSON
    // {extension: {key: value JSON}} a TABS "sessionValue" command gave,
    // after a restart). Changes fire tabs.onUpdated. Any thread; a closed
    // view is ignored.
    void SetBrowserTabProperties(BWebKitView*, const BMessage& properties);
    // A window's: "type" ("normal" or "popup": a window without tab strip
    // or toolbar), "state" ("normal", "minimized", "maximized",
    // "fullscreen"), "session_values" (as for a tab). Any thread.
    void SetBrowserWindowProperties(const BMessenger& window, const BMessage& properties);
    // replacement takes the place of old as the same tab (an unloaded copy,
    // or the other kind of view for an extension page): extensions hear
    // tabs.onReplaced instead of a closed and a new tab. Call while both
    // views are alive, before submitting the window's tabs. Any thread.
    void SetBrowserTabReplaced(BWebKitView* old, BWebKitView* replacement);
    // Whether a tab's page can be shown in Reader view and is (extensions'
    // Tab.isArticle and isInReaderMode; a change fires tabs.onUpdated). Any
    // thread; a closed view is ignored.
    void SetBrowserTabReader(BWebKitView*, bool available, bool active);
    // A browser window's frame in screen coordinates (extensions'
    // Window.left/top/width/height). Report it when the window is shown,
    // moved or resized. Any thread.
    void SetBrowserWindowFrame(const BMessenger& window, BRect frame);
    // The toolbar button (screen coordinates) an extension's action popup in
    // window opens under, right-aligned with it, or above it near the
    // screen's bottom: report each button when it is shown or moves (an
    // invalid rect when it is gone), and the overflow button for an action in
    // the overflow menu before activating it. Without one the popup opens at
    // the top right of the window's page. Any thread.
    void SetExtensionActionAnchor(const BMessenger& window, const char* extensionIdentifier, BRect button);
    // Extensions' history.onVisited ("visited", a HistoryItem object),
    // history.onVisitRemoved ("removed", {allHistory, urls}) and Firefox's
    // history.onTitleChanged ("titleChanged", {url, title}), as JSON. Report
    // visits and removals of the browser's history, not of private windows.
    // Any thread.
    void NotifyHistoryChanged(const char* event, const char* json);
    // An event of the namespaces the browser answers with NAMESPACE commands:
    // event is "readingList.onEntryAdded", "fontSettings.onFontChanged",
    // "browserSettings.onChange" ([setting name, {value, controller?,
    // controllable?}]), "system.display.onDisplayChanged",
    // "system.storage.onAttached", ...; json a JSON array of the listeners'
    // arguments. Any thread.
    void NotifyExtensionEvent(const char* event, const char* json);
    // Extensions' bookmarks.onCreated ("created", a BookmarkTreeNode),
    // onRemoved ("removed", {parentId, index, node}), onChanged ("changed",
    // {title, url?}) and onMoved ("moved", {parentId, index, oldParentId,
    // oldIndex}) for the bookmark with this identifier, as JSON; Chrome's
    // onChildrenReordered ("childrenReordered", {childIds}) for a folder, and
    // onImportBegan / onImportEnded ("importBegan", "importEnded", identifier
    // and JSON empty) around an import of bookmarks. Any thread.
    void NotifyBookmarksChanged(const char* event, const char* identifier, const char* json);
    // Extensions' sessions.onChanged: a tab or window was closed, restored or
    // forgotten (not of private windows). Any thread.
    void NotifySessionsChanged();
    // Extensions' management.onInstalled, onUninstalled, onEnabled and
    // onDisabled ("installed", "uninstalled", "enabled", "disabled"; json is
    // the ExtensionInfo, the id as a JSON string for "uninstalled") for
    // extension, and runtime.onUpdateAvailable ("update_available", json
    // {version}) for extension itself: a new version is ready and installs
    // shortly. Any thread.
    void NotifyExtensionsChanged(const char* event, const char* extension, const char* json);

    // Configure on the application thread. A local listener receives
    // B_WEBKIT_BROWSER_COMMAND requests; an invalid messenger clears it and
    // extensions then get "not implemented" errors instead of waiting. Changing
    // the listener fails its outstanding commands. B_NOT_SUPPORTED means this
    // WebKit build has extensions disabled.
    status_t SetBrowserCommandListener(const BMessenger&);
    // Answer from any looper; B_OK as status means the command was performed.
    // createdViews names the tabs made for OPEN_TAB (exactly one) or
    // OPEN_WINDOW (one or more); call from the looper owning those live views,
    // after submitting SetBrowserWindowTabs for their window, so the engine can
    // resolve them. error optionally explains a failure to the extension.
    // Unknown, answered and expired identifiers are ignored.
    void RespondToBrowserCommand(uint64 identifier, status_t status,
        const std::vector<BWebKitView*>& createdViews = { }, const char* error = nullptr);
    // Answers a query command (the HISTORY_* commands) with its result as
    // JSON (UTF-8), as each command documents. Any thread.
    void RespondToBrowserCommandWithData(uint64 identifier, status_t status, const char* json, const char* error = nullptr);

    // Configure permission consent on the application thread. B_NOT_SUPPORTED
    // means this WebKit build has extensions disabled. B_BUSY prevents listener
    // replacement while requests are pending. Only local targets are accepted.
    status_t SetExtensionPermissionListener(const BMessenger&);
    // Replies/cancellation can be submitted from any looper. Only a live,
    // displayed request accepts a decision; duplicate/stale IDs are ignored.
    void RespondToExtensionPermissionRequest(const char* identifier, bool allowed);
    void CancelExtensionPermissionRequests();

    // Submit from any looper; B_OK queues work, it does not indicate success.
    // reply must be a live local messenger; identifier must be in [1, UINT64_MAX-1].
    // PREPARED contains identifier/error and, on success, token/name/version/
    // description/fingerprint strings, manifest_version (double), the complete
    // parsed/localized manifest_json, verified_crx_id (empty for other formats),
    // and repeated recognized permission/origin
    // strings (including content-script origins). Inspect manifest_json for
    // requirements WebKit does not recognize. The token owns a package snapshot
    // in this context. CRX3 loads must use the verified signer ID. This verifies
    // package integrity/identity, not Chrome Web Store provenance.
    // Preparation grants no permissions and executes no code.
    // At most eight preparations/snapshots may be outstanding per context.
    status_t PrepareExtension(const char* path, const BMessenger& reply, uint64 identifier);
    void CancelExtensionPreparation(uint64 identifier);
    // Release a prepared token. Optional DISCARDED reply contains identifier/error.
    void DiscardPreparedExtension(const char* token, const BMessenger& reply = BMessenger(), uint64 identifier = 0);
    // Query on the application thread after queued looper submissions drain.
    // Cancellation replies immediately but
    // disk work may still be finishing. Keep the context and RunLoop alive
    // until this returns false before application shutdown.
    bool HasPendingExtensionPreparations() const;

    // Activate exactly the approved prepared snapshot. The host supplies a
    // stable identity and the fingerprint from its consent/installation record.
    // UserApproved replaces saved grants with these explicit permission/origin
    // lists, including empty lists. Startup/update require empty lists and
    // restore saved grants only when the recorded resource fingerprint matches.
    // Private contexts require allowPrivateBrowsing and explicit UserApproved
    // grants. File URL access is independent and defaults to disabled.
    // LOADED carries identifier/error, extension_identifier, and on success
    // fingerprint/base_url. Success consumes the preparation token and means
    // the controller loaded the context; background execution is asynchronous.
    // ExtensionUpdate loads a new version of an installed extension in place
    // of the version the host unloaded before: it keeps that version's saved
    // state, storage, website data and grants (those the new version still
    // declares), permissions/origins name access the user approved on top of
    // them, and the extension hears runtime.onInstalled with reason "update"
    // and previousVersion.
    status_t LoadPreparedExtension(const char* token, const BWebKitExtensionLoadOptions&,
        const BMessenger& reply, uint64 identifier);
    // The host obtains these values from its saved installation catalog.
    // LOADED also reports installation_identifier and installation_order, and
    // new_tab_url when the manifest overrides the new tab page, and
    // sidebar_url and sidebar_title when it has a sidebar (Firefox's
    // sidebar_action, Chrome's side_panel), for CreateExtensionView,
    // options_url and options_in_tab (bool) when it has an options page
    // (options_ui, options_page), and omnibox_keyword when it has an
    // address bar keyword (manifest omnibox).
    status_t LoadPreparedExtension(const char* token, const BWebKitExtensionLoadOptions&,
        const BWebKitExtensionInstallation&, const BMessenger& reply, uint64 identifier);
    // Create on the application thread after an extension has loaded. This
    // dedicated view uses that extension's CSP, origin, and privileged context;
    // its top-level navigation stays within the extension. The caller owns the
    // returned view and may attach it to a native window. Returns nullptr and
    // an optional status on failure; notifications use the usual view protocol.
    BWebKitView* CreateExtensionView(BRect, const char* name, const char* extensionIdentifier,
        const BMessenger& notificationTarget, status_t* error = nullptr);
    // Extensions' developer tools (devtools_page, devtools.*). When the
    // host's developer tools open for a tab, create (on the application
    // thread, the window of inspected locked) a hidden view of each loaded
    // extension's devtools_page, already loading; tools names the tools
    // window (non-zero, unique while it is open) in DEVTOOLS commands and
    // DevToolsExtensionEvent; theme is "light" or "dark". The caller owns the
    // views and keeps them, hidden, while the tools are open.
    struct DevToolsPage {
        BWebKitView* view = nullptr;
        std::string extensionIdentifier;
    };
    status_t CreateExtensionDevToolsPages(BRect, BWebKitView& inspected, uint64 tools, const char* theme,
        const BMessenger& notificationTarget, std::vector<DevToolsPage>& pages);
    // The page of the panel a DEVTOOLS "panels.create" command asked for,
    // already loading. Application thread.
    BWebKitView* CreateExtensionDevToolsPanel(BRect, uint64 panel, const BMessenger& notificationTarget,
        status_t* error = nullptr);
    // What the tools window tells extensions, from any looper: "panel-shown"
    // and "panel-hidden" (panel; shown once its page has loaded),
    // "navigated" (argument: the page's new address as a JSON string),
    // "request-finished" (a HAR entry), "theme" ("\"light\"" or "\"dark\""),
    // "selection-changed" (the Elements panel's selection, $0).
    status_t DevToolsExtensionEvent(uint64 tools, const char* event, const char* argumentJSON = nullptr, uint64 panel = 0);

    // UNLOADED carries identifier/error/extension_identifier. This disables the
    // runtime; it does not remove the installed package or its stored data.
    status_t UnloadExtension(const char* extensionIdentifier, const BMessenger& reply, uint64 identifier);
    // Lets a loaded extension see and act on private pages (those of the
    // contexts created from this one), or stops it, at once: its content
    // scripts and rules are added to or taken from open private pages and
    // CHANGED is sent to the action listener. The host keeps the choice and
    // passes it as allowPrivateBrowsing at the next load. Any looper; an
    // extension that is not loaded is ignored.
    status_t SetExtensionPrivateAccess(const char* extensionIdentifier, bool allowed);

    // Configure on the application thread. A local listener receives CHANGED
    // invalidations after load/unload, live action-property changes or changed
    // command shortcuts (GetExtensionCommands). An invalid messenger clears
    // it. Query again after changing the active tab.
    status_t SetExtensionActionListener(const BMessenger&);
    // Submit from any looper. ACTIONS contains identifier/error and repeated
    // action messages for this window's active page. Each action contains
    // extension_identifier/name/title/badge strings, enabled/has_popup bools,
    // load_identifier and page_identifier uint64 values, and badge_background_rgba
    // and badge_text_rgba uint32 colors packed as 0xRRGGBBAA. Optional icon_bgra is
    // exactly 16*16*4 bytes of unpremultiplied BGRA pixels, top row first, and
    // optional icon_bgra_32 the same at 32*32 for a high density screen.
    // An extension with a page action (manifest page_action) has a second
    // action message with page_action true, after its own: shown (bool:
    // the extension shows it for this page; draw no button otherwise) and the
    // fields above, and pinned (false: Firefox shows it in the address
    // bar's page actions menu, not as a button). options_url (string, also in LOADED) names the
    // extension's options page for an "Options" item, with options_in_tab
    // (bool: false when the extension asks for it in the browser's own
    // settings rather than a tab).
    status_t GetExtensionActions(const BMessenger& window, const BMessenger& reply, uint64 identifier);
    // Trusted native user input only. Both IDs must come from the displayed
    // snapshot. The window must still be focused on that page, the extension
    // must still have that load identity and its current action must be enabled.
    // B_OK in ACTIVATED means dispatch accepted; popup loading is asynchronous.
    // This grants the normal action user gesture/activeTab permission.
    status_t ActivateExtensionAction(const char* extensionIdentifier, const BMessenger& window,
        uint64 loadIdentifier, uint64 pageIdentifier, const BMessenger& reply, uint64 identifier);
    // As above, for the page action's button with pageAction, and with the
    // click's modifiers (B_SHIFT_KEY, B_CONTROL_KEY, B_COMMAND_KEY, B_OPTION_KEY)
    // and button (0: primary, 1: middle) for Firefox's OnClickData.
    status_t ActivateExtensionAction(const char* extensionIdentifier, const BMessenger& window,
        uint64 loadIdentifier, uint64 pageIdentifier, const BMessenger& reply, uint64 identifier,
        bool pageAction, uint32 modifiers, int32 button);
    // The extensions' menu items (menus, contextMenus) for one of the
    // browser's own menus: context "action" (the toolbar button's menu, of
    // extensionIdentifier; with page_action the page action's), "tab" (the
    // tab strip's menu for tab), "bookmark" (bookmarkIdentifier, a decimal
    // BOOKMARKS identifier) or "tools_menu"; for every extension when
    // extensionIdentifier is null. tab is the tab the menu is for (the
    // window's shown tab for the others). MENU to reply carries identifier,
    // error and repeated "menu" messages, one an extension that has items:
    // extension_identifier, name, and repeated "item" messages: title,
    // token (uint64; 0 for a submenu), enabled, checkable, checked, radio
    // (bools), separator (bool), optional icon_bgra (16*16*4 BGRA bytes, as
    // for actions) and its submenu's "item" messages. Show them, then call
    // PerformExtensionMenuItem with the chosen token, and
    // ExtensionMenuClosed when the menu closes (menus.onHidden). An
    // "action" menu has at most ACTION_MENU_TOP_LEVEL_LIMIT (6) items at the
    // top. Any looper.
    status_t GetExtensionMenu(const char* extensionIdentifier, const char* context, BWebKitView* tab,
        const BMessenger& reply, uint64 identifier, bool pageAction = false, const char* bookmarkIdentifier = nullptr);
    // modifiers and button as for ActivateExtensionAction. Any looper.
    void PerformExtensionMenuItem(uint64 token, uint32 modifiers = 0, int32 button = 0);
    void ExtensionMenuClosed();
    // What the browser tells extensions about its own parts, from any
    // looper; extensionIdentifier null for all extensions; json an object.
    //   "action.userSettings" {isOnToolbar}: whether the extension's button
    //       is pinned to the toolbar (action.getUserSettings; send it when
    //       the extension loads and whenever it changes).
    //   "omnibox.inputStarted" {}, "omnibox.inputChanged" {text, request
    //       (a number the EXTENSION_UI "omnibox.suggest" command answers
    //       with)}, "omnibox.inputEntered" {text, disposition
    //       ("currentTab", "newForegroundTab", "newBackgroundTab")},
    //       "omnibox.inputCancelled" {}, "omnibox.deleteSuggestion" {text}:
    //       the address bar in the extension's keyword mode.
    //   "sidePanel.opened" / "sidePanel.closed" {}: the extension's sidebar
    //       in tab's window (tab: its shown tab).
    //   "theme.changed" {colors: Firefox's theme colours of the browser's
    //       windows ("frame", "tab_background_text", "toolbar",
    //       "toolbar_text", "toolbar_field", "toolbar_field_text", "popup",
    //       "popup_text", "sidebar", "sidebar_text", ... as CSS colours)}:
    //       theme.getCurrent's answer, and theme.onUpdated when it changes
    //       (for all extensions).
    status_t NotifyExtensionUIEvent(const char* extensionIdentifier, const char* event, const char* json, BWebKitView* tab = nullptr);
    // Load the action's popup page hidden before the button is clicked (call
    // when the pointer enters the button); the click then only shows it. Same
    // identity checks as ActivateExtensionAction, but no user gesture, no
    // activeTab grant and no reply. Ignored while that extension has a popup.
    status_t PreloadExtensionAction(const char* extensionIdentifier, const BMessenger& window,
        uint64 loadIdentifier, uint64 pageIdentifier);
    // A click on a notification an extension showed: the system starts the
    // browser with "--summit-extension-notification-click", the extension's
    // identifier, the notification's, its title and the titles of up to two
    // buttons (the running instance gets them as arguments). The extension hears
    // notifications.onClicked, or with button (0 or 1, the user picked one of
    // those titles) notifications.onButtonClicked. Any thread.
    status_t ExtensionNotificationClicked(const char* extensionIdentifier, const char* notification, int32 button = -1);

    // Keyboard shortcuts of the loaded extensions (manifest "commands"). Any
    // looper. COMMANDS contains identifier/error and repeated "command"
    // messages with extension_identifier, extension_name, name (the command's;
    // "_execute_action", "_execute_browser_action" and "_execute_page_action"
    // open the extension's action as a click on its button does), description,
    // shortcut (its keys now, as "Ctrl+Shift+Y": Ctrl, Alt and Shift, then a
    // letter, a digit, F1-F19, Comma, Period, Space, Insert, Delete, Home,
    // End, PageUp, PageDown, Up, Down, Left, Right, or a media key alone;
    // empty for none) and suggested_shortcut (the manifest's: its "linux" key,
    // else its "default"). CHANGED goes to the action listener when they
    // change, also by commands.update().
    status_t GetExtensionCommands(const BMessenger& reply, uint64 identifier);
    // Trusted native user input only: the user pressed one of an extension's
    // shortcuts in window, which must be focused. Runs the command for its
    // active tab with a user gesture and the activeTab grant: the extension
    // hears commands.onCommand with that tab, or its action opens. Any looper.
    status_t PerformExtensionCommand(const char* extensionIdentifier, const char* command, const BMessenger& window);
    // Changes a command's keys as commands.update() does, saved with the
    // extension's state: shortcut in the form above, empty for none, or
    // nullptr for the manifest's again (commands.reset()). The extension hears
    // commands.onChanged. The optional reply is COMMANDS with identifier and
    // error only. Any looper.
    status_t SetExtensionCommandShortcut(const char* extensionIdentifier, const char* command, const char* shortcut,
        const BMessenger& reply = BMessenger(), uint64 identifier = 0);

    // Erases what an extension kept in this profile, when it is removed: its
    // storage (storage.local and storage.sync, saved permissions and
    // settings, registered scripts, rules), the website data of its own
    // webkit-extension: origin (local storage, IndexedDB, service workers,
    // caches, cookies) and the unpacked copies of package, its archive (may
    // be null). B_BUSY while the extension is loaded. DATA_REMOVED carries
    // identifier/error/extension_identifier. Any looper.
    status_t RemoveExtensionData(const char* extensionIdentifier, const char* package, const BMessenger& reply, uint64 identifier);

    // Configure on the application thread before downloads start. The directory
    // must already exist, be writable, and have an absolute UTF-8 path. Existing
    // files are never overwritten. Both setters return B_BUSY while downloads
    // are pending. No directory is chosen implicitly, including in private mode.
    status_t SetDownloadListener(const BMessenger&);
    status_t SetDownloadDirectory(const char*);
    // Cancellation may be requested from any looper while this context is alive.
    // Completion is asynchronous. An engine finish/failure that wins the race
    // retains its result; otherwise the terminal result is CANCELLED.
    // Cancelling removes the partial file.
    void CancelDownload(uint64 identifier);
    void CancelAllDownloads();
    // Pausing stops a download as cancelling does, from any looper, but keeps
    // its partial file: FINISHED has result PAUSED (unless the transfer ended
    // first) and partial true once the file exists.
    void PauseDownload(uint64 identifier);
    void PauseAllDownloads();
    // On (off by default): a failed transfer keeps its partial file too, to be
    // resumed. Application thread, while no download is pending.
    status_t SetKeepFailedDownloads(bool);
    // Continues a download that was paused, failed or cut off (for example by
    // a crash) in its partial file at path, on the application thread. path
    // must be in the download directory and not be written by another
    // download; when it is empty or the file is gone the download starts
    // afresh (a new file for an empty path). The new download asks url for
    // the rest from the file's size (Range) if the file is unchanged on the
    // server (If-Range with validator, as its earlier download reported).
    // Without a validator, an answer whose total size is not expectedSize
    // (when that is >= 0) fails rather than mixing two files. A server that
    // sends the whole file instead starts it over from zero (restarted).
    // identifier receives the new download's; its notifications follow as
    // for any other, to view's window when view is valid.
    status_t ResumeDownload(const char* url, const char* path, const char* validator, int64 expectedSize,
        const BMessenger& view, uint64* identifier);
    // The answer to B_WEBKIT_DOWNLOAD_DESTINATION: an absolute path in an
    // existing folder (written over if it exists, as the user chose), or
    // nullptr to cancel the download (FINISHED with result CANCELLED). Any thread.
    void SetDownloadDestination(uint64 identifier, const char* path);
    // Query on the application thread after queued view commands have drained.
    // Keep its RunLoop and this context alive until cancellation replies finish.
    bool HasPendingDownloads() const;

    // Removes B_WEBKIT_DATA_* (WebKitEmbedding.h) of every page of this
    // context, of all time, and answers B_WEBKIT_WEBSITE_DATA_REMOVED
    // ("identifier", "error" on failure) to reply. Storage that extensions keep
    // under their own webkit-extension: origins (local storage, IndexedDB,
    // service workers) survives unless includeExtensions is true, as clearing a
    // browser's site data does not reset its extensions. Any looper.
    void RemoveWebsiteData(uint32 types, const BMessenger& reply, uint64 identifier, bool includeExtensions = false);
    // As above, for what changed from since on (seconds since the epoch):
    // cookies and caches by their own times; storage (local storage,
    // IndexedDB, service workers), which keeps no times, of the sites in
    // hosts only (those the host's history saw in that time; compared by
    // registrable domain). Extensions' storage is kept.
    void RemoveWebsiteDataSince(uint32 types, int64 since, const std::vector<std::string>& hosts, const BMessenger& reply,
        uint64 identifier);
    // The sites that keep B_WEBKIT_DATA_* data and how much, as
    // B_WEBKIT_WEBSITE_DATA_SIZES to reply. Extensions' own data is left out.
    void FetchWebsiteDataSizes(uint32 types, const BMessenger& reply, uint64 identifier);
    // Removes the B_WEBKIT_DATA_* data of the sites named as
    // FetchWebsiteDataSizes names them, their cookies included, and answers
    // B_WEBKIT_WEBSITE_DATA_REMOVED.
    void RemoveWebsiteDataOfSites(uint32 types, const std::vector<std::string>& sites, const BMessenger& reply, uint64 identifier);

    // Trusts a server certificate that failed verification (self-signed,
    // expired, issued for another name or by an unknown authority) for host,
    // as the user decided after a load failed with "loadErrorCertificate"
    // (WebKitView.h). sha256 is that notification's
    // "loadErrorCertificateSHA256". Requests of this context's pages to host
    // then accept that certificate, and only that one; a changed certificate
    // fails again. Not stored: the host keeps its users' decisions and gives
    // them again after a restart. Any thread.
    void AllowServerCertificate(const char* host, const char* sha256);
    // Withdraws AllowServerCertificate() for host, or for every host when host
    // is null or empty. Any thread.
    void ForgetServerCertificates(const char* host = nullptr);

    // Site permissions (B_WEBKIT_PERMISSION_REQUESTED and the messages after
    // it). Any thread; an invalid messenger denies every request. Requests
    // waiting for an answer are denied when the listener changes.
    status_t SetPermissionListener(const BMessenger&);
    void RespondToPermissionRequest(uint64 identifier, bool allowed);
    // Answers a "screen" request with the device_id the user chose (or any
    // request; the device is ignored for the others).
    void RespondToMediaPermissionRequest(uint64 identifier, bool allowed, const char* deviceId);
    // The same, for a "screen" request with "audio": shareAudio shares what
    // the computer plays with the screen (getDisplayMedia's audio track).
    void RespondToMediaPermissionRequest(uint64 identifier, bool allowed, const char* deviceId, bool shareAudio);
    // The host's decision for an origin: state 1 allows, 0 denies, -1 forgets
    // it (the page asks again). Pages see it at once (Notification.permission,
    // navigator.permissions.query()). The engine stores nothing: give the
    // saved decisions again after every start. Any thread.
    // Two more apply to the next main-frame navigation of the origin, and
    // origin may be "*" for every origin without its own entry:
    //   "autoplay": 0 media may play by itself, 1 only without sound,
    //               2 not before the user interacts with the page.
    //   "popups":   1 the page opens windows without a click, 0 only with.
    // Cross-site tracking prevention (WebKit's, as in Safari) is on unless
    // turned off: third parties (cross-site frames and requests) have only
    // their partitioned cookies, unless the user grants a frame its cookies
    // when it asks (document.requestStorageAccess(), a "storage-access"
    // PERMISSION_REQUESTED). It applies to every store of this context
    // (containers too) at once:
    //   "cross-site-tracking" for "*": 1 prevent (the default), 0 allow.
    //   "cross-site-cookies" for a site ("example.com" or an origin): 1 its
    //               pages' third parties keep their cookies (an exception,
    //               for a sign-in that needs them), -1 removes it.
    //   "storage-access" for a site pair, origin as in its request: a saved
    //               answer to that question (1 allow, 0 deny, -1 ask again).
    // Summit's content blocker (BWebKitSetContentRuleLists) for a site, a
    // host name that covers its subdomains ("example.com"): 0 off on its
    // pages (from their next navigation), -1 removes the exception:
    //   "content-blocker"
    // Fingerprinting protection (#322, #323), from a page's next main-frame
    // navigation: 1 for "*" protects every site, 0 for "*" (or no entry)
    // none; for a host name ("example.com", covering its subdomains) 0
    // excepts the site, 1 protects it, -1 removes the exception. A
    // protected page reads canvas, WebGL, WebGPU and Web Audio results with
    // a little noise of its site and this context (the same in all its tabs
    // until the context goes), and sees reduced values: the page's window
    // as the screen, a fixed processor count, only Summit's own fonts, one
    // language, generic WebGL and WebGPU strings. Pages of WebDriver
    // sessions are never protected:
    //   "fingerprinting"
    void SetSitePermission(const char* permission, const char* origin, int32 state);
    // Known fingerprinting scripts (#323): sites ("example.com") whose
    // scripts, loaded as third parties into a page under fingerprinting
    // protection, lose canvas and audio read-back, the screen, speech voices
    // and the processor count (WebKit's script tracking privacy). Replaces
    // the list of every context. Any thread.
    void SetFingerprintingScriptHosts(const std::vector<std::string>& sites);
    // The network settings of this context's session (Summit #325, #327,
    // #329, #338), as JSON: its proxy, secure DNS, whether third-party
    // network state is kept per top-level site, and Global Privacy Control
    // (Sec-GPC and navigator.globalPrivacyControl):
    //   {"proxy": {"mode": "system" | "none" | "manual", "http": "host:port",
    //     "https": "host:port", "socks": "host:port", "socksResolves": true,
    //     "bypass": "localhost,.example.com", "user": "", "password": ""},
    //    "dns": {"mode": "system" | "automatic" | "secure",
    //     "url": "https://…/dns-query", "bootstrap": ["192.0.2.1"]},
    //    "partition": true, "gpc": true}
    // Requests started from then on follow it; "" goes back to libcurl's
    // defaults. Any thread.
    void SetNetworkSettings(const char* json);
    // Replaces the main-frame navigation filter (nullptr: none). Any thread.
    void SetNavigationFilter(std::shared_ptr<BWebKitNavigationFilter>);
    // Whether tracking prevention saw the user interact with site (a
    // registrable domain: a click, a key press or a tap in one of its pages
    // as the top document, in the last 30 days). answer runs on the
    // application thread; false when tracking prevention is off. Any thread.
    void HadUserInteraction(const char* site, std::function<void(bool)> answer);
    // The proxy extensions control (chrome.proxy.settings,
    // browser.proxy.settings; Summit #329): handler is called on the
    // application thread with the value of the extension installed last that
    // set one (JSON as the extension gave it, "" for none) and its name, for
    // normal pages and for private ones (only extensions allowed there).
    // The host applies it with SetNetworkSettings. Any thread.
    static void SetExtensionProxyHandler(std::function<void(const std::string& regularJSON, const std::string& regularExtension,
        const std::string& privateJSON, const std::string& privateExtension)> handler);
    // The privacy settings extensions may control that the host applies
    // itself (chrome.privacy.services/websites, browser.privacy; #378):
    // the user's own values, a JSON object of setting name -> boolean
    // ("services.passwordSavingEnabled", "services.autofillEnabled",
    // "services.autofillAddressEnabled", "services.autofillCreditCardEnabled",
    // "websites.thirdPartyCookiesAllowed", "websites.resistFingerprinting",
    // "websites.trackingProtectionMode" (tracker blocking on),
    // "network.globalPrivacyControl" and "network.httpsOnlyMode", the last
    // two read-only for extensions), given at start and when the user
    // changes one; and the handler, called on the application thread with
    // the values in force for normal and for private pages (the same form:
    // the controlling extensions' values over the user's) when they change,
    // which the host applies without changing the user's own. An extension
    // that unloads gives the user's value back. Without a handler extensions
    // cannot change them. Any thread.
    static void SetExtensionPrivacyDefaults(const std::string& json);
    static void SetExtensionPrivacyHandler(std::function<void(const std::string& regularJSON, const std::string& privateJSON)> handler);
    void NotificationClicked(uint64 identifier);
    void NotificationClosed(uint64 identifier);
    // A position in degrees, its accuracy in metres and when it was taken
    // (seconds since the epoch). Any thread.
    void SetGeolocationPosition(double latitude, double longitude, double accuracy, double timestamp);
    void GeolocationUnavailable(const char* message);

    // WebDriver (WebKitWebDriver, a "summitdriver"): opens the remote
    // automation socket on address:port ("127.0.0.1" keeps it local) for this
    // profile, once per application. A driver connected there starts an
    // automation session, and asks for its browsing contexts with
    // B_WEBKIT_BROWSER_COMMAND OPEN_WINDOW (or OPEN_TAB) carrying
    // automation (bool) true: the host opens them, marks them as automated
    // (Safari's orange address field) and answers as for an extension. Their
    // pages are then driven: navigated, scripted, clicked and typed into,
    // and photographed. browserName/browserVersion answer the session's
    // capabilities. Application thread; B_NOT_ALLOWED for a private context
    // or a container, B_BUSY once another context opened it, B_ERROR when
    // the socket cannot be opened, B_NOT_SUPPORTED without WebDriver support.
    status_t EnableRemoteAutomation(const char* address, uint16 port,
        const char* browserName, const char* browserVersion);

private:
    friend class BWebKitView;
    std::shared_ptr<WebKit::WebViewContextHaiku> m_context;
    // Inspector sessions of extension background pages.
    friend class BWebKitInspectorSession;
    status_t m_status { B_NO_INIT };
    const bool m_private;
    const uint32 m_container { 0 };
};
