/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "ExtensionPackageRegistryHaiku.h"
#include "WebExtensionTimingHaiku.h"
#include "haiku/ExtensionActionPopupHaiku.h"

#if ENABLE(WK_WEB_EXTENSIONS)
#include "APIError.h"
#include "APIPageConfiguration.h"
#include "BrowserTabRegistryHaiku.h"
#include "WebExtensionAction.h"
#include "WebExtensionTab.h"
#include "WebExtensionMatchPattern.h"
#include "WebExtensionControllerConfiguration.h"
#include "WebExtensionCommand.h"
#include "WebExtensionCommandShortcut.h"
#include "WebExtensionContextProxyMessages.h"
#include "UIProcess/Extensions/haiku/WebExtensionContextMenusHaiku.h"
#include "WebExtensionPermission.h"
#include "WebExtensionWebsiteData.h"
#include "WebsiteDataFetchOption.h"
#include "WebsiteDataRecord.h"
#include "WebsiteDataStore.h"
#include "haiku/WebExtensionCRXHaiku.h"
#include "haiku/WebExtensionResourcePathsHaiku.h"
#include "haiku/WebExtensionStagingDirectoryHaiku.h"
#include "haiku/WebExtensionStateHaiku.h"
#include "WebExtensionPackageFamily.h"
#include "WebKitContext.h"
#include <WebCore/GraphicsContext.h>
#include <WebCore/Icon.h>
#include <WebCore/ImageBuffer.h>
#include <WebCore/PixelBuffer.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <vector>
#include <utility>
#include <wtf/RunLoop.h>
#include <wtf/ASCIICType.h>
#include <wtf/FileSystem.h>
#include <wtf/UUID.h>

namespace WebKit {

// Permissions plus origins one installation may grant.
static constexpr size_t maximumExtensionGrants = 4096;

std::shared_ptr<ExtensionPackageRegistryHaiku> ExtensionPackageRegistryHaiku::create(Ref<WebExtensionController>&& controller, bool privateBrowsing)
{
    ASSERT(RunLoop::isMain());
    return std::shared_ptr<ExtensionPackageRegistryHaiku>(new ExtensionPackageRegistryHaiku(WTF::move(controller), privateBrowsing));
}

ExtensionPackageRegistryHaiku::ExtensionPackageRegistryHaiku(Ref<WebExtensionController>&& controller, bool privateBrowsing)
    : m_controller(WTF::move(controller))
    , m_privateBrowsing(privateBrowsing)
    , m_queue(WorkQueue::create("WebKit.ExtensionPackages"_s, WorkQueue::QOS::Utility))
{
}

ExtensionPackageRegistryHaiku::~ExtensionPackageRegistryHaiku()
{
    shutdown();
}

status_t ExtensionPackageRegistryHaiku::reply(const BMessenger& target, uint32 what, uint64_t identifier, status_t error, BMessage* details)
{
    BMessage message = details ? *details : BMessage();
    message.what = what;
    if (auto status = message.AddUInt64("identifier", identifier); status != B_OK)
        return status;
    if (auto status = message.AddInt32("error", error); status != B_OK)
        return status;
    return target.SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
}

// Checking an XPI's signature reads and hashes every file of the package
// (1Password: 1,000 files, 47 MB; 50 ms on a laptop, 90 ms on the X399), on
// every launch. A package from the package cache was hashed against its
// record before this, so the verdict for those exact files is kept beside
// the record ("xpi-signature", with the fingerprint it was made for) and
// read back while the fingerprint still matches.
// SUMMIT_XPI_SIGNATURE_CACHE=0 checks the signature every time.
static WebExtensionXPISignatureHaiku xpiSignatureOfSnapshotHaiku(const WebExtensionPackageSnapshotHaiku& snapshot)
{
    using Status = WebExtensionXPISignatureHaiku::Status;
    static const bool cacheEnabled = [] {
        const char* value = std::getenv("SUMMIT_XPI_SIGNATURE_CACHE");
        return !value || std::strcmp(value, "0");
    }();
    auto directory = makeUTF8CString(snapshot.path()).toStdString();
    if (!cacheEnabled || !snapshot.isPersistent() || snapshot.fingerprint().length() != 64)
        return verifyWebExtensionXPISignatureHaiku(directory);
    static constexpr auto header = "Kunanyi-WebExtension-XPISignature-v1";
    auto fingerprint = makeUTF8CString(snapshot.fingerprint()).toStdString();
    auto verdictPath = makeUTF8CString(FileSystem::pathByAppendingComponent(FileSystem::parentPath(snapshot.path()), "xpi-signature"_s)).toStdString();
    if (FILE* input = std::fopen(verdictPath.c_str(), "r")) {
        std::vector<std::string> lines;
        char buffer[1024];
        while (lines.size() < 6 && std::fgets(buffer, sizeof buffer, input)) {
            std::string line(buffer);
            if (line.empty() || line.back() != '\n')
                break;
            line.pop_back();
            lines.push_back(std::move(line));
        }
        std::fclose(input);
        if (lines.size() == 5 && lines[0] == header && lines[1] == fingerprint && lines[2].size() == 1 && lines[2][0] >= '0' && lines[2][0] <= '2') {
            WebExtensionXPISignatureHaiku cached;
            cached.status = static_cast<Status>(lines[2][0] - '0');
            cached.signer = lines[3];
            cached.error = lines[4];
            SUMMIT_EXTENSION_TIMING("XPI signature of %s from the package cache", directory.c_str());
            return cached;
        }
    }
    auto result = verifyWebExtensionXPISignatureHaiku(directory);
    SUMMIT_EXTENSION_TIMING("XPI signature of %s checked", directory.c_str());
    auto oneLine = [](const std::string& text) { return text.find('\n') == std::string::npos && text.size() < 512; };
    if (!oneLine(result.signer) || !oneLine(result.error))
        return result;
    // Written whole and renamed into place; a reader takes only a complete
    // file for the same fingerprint, anything else is checked again.
    auto temporary = verdictPath + ".tmp";
    if (FILE* output = std::fopen(temporary.c_str(), "w")) {
        bool written = std::fprintf(output, "%s\n%s\n%c\n%s\n%s\n", header, fingerprint.c_str(),
            static_cast<char>('0' + static_cast<int>(result.status)), result.signer.c_str(), result.error.c_str()) > 0;
        written = !std::fclose(output) && written;
        if (!written || std::rename(temporary.c_str(), verdictPath.c_str()))
            std::remove(temporary.c_str());
    }
    return result;
}

void ExtensionPackageRegistryHaiku::prepare(String&& path, const BMessenger& target, uint64_t identifier)
{
    ASSERT(RunLoop::isMain());
    status_t error = B_OK;
    if (m_shutdown)
        error = B_CANCELED;
    else if (!identifier || identifier == std::numeric_limits<uint64_t>::max() || path.isEmpty() || !path.startsWith('/') || path.contains('\0'))
        error = B_BAD_VALUE;
    else if (m_requests.contains(identifier))
        error = B_NAME_IN_USE;
    else if (m_inFlight + m_prepared.size() >= 8)
        error = B_BUSY;
    if (error != B_OK) {
        reply(target, B_WEBKIT_EXTENSION_PACKAGE_PREPARED, identifier, error);
        return;
    }
    auto operation = ++m_nextOperation;
    m_requests.add(identifier, Request { target, operation });
    ++m_inFlight;
    SUMMIT_EXTENSION_TIMING("prepare %s queued", makeUTF8CString(path).legacyCStringPointer());
    m_queue->dispatch([weakThis = weak_from_this(), path = path.isolatedCopy(), identifier, operation] {
        auto prepared = prepareWebExtensionPackageHaiku(path);
        SUMMIT_EXTENSION_TIMING("prepare %s %s", makeUTF8CString(path).legacyCStringPointer(), prepared ? "unpacked" : "failed");
        // Mozilla's signature of a Firefox package, checked over its unpacked
        // files here rather than on the main loop (it reads every file).
        WebExtensionXPISignatureHaiku xpiSignature;
        if (prepared)
            xpiSignature = xpiSignatureOfSnapshotHaiku(*prepared);
        std::expected<WebExtensionPackageSnapshotHaiku, WebExtensionPackageErrorHaiku> isolated = prepared
            ? std::expected<WebExtensionPackageSnapshotHaiku, WebExtensionPackageErrorHaiku> { WTF::move(*prepared).isolatedCopy() }
            : std::unexpected(prepared.error());
        RunLoop::mainSingleton().dispatch([weakThis, identifier, operation, prepared = WTF::move(isolated), xpiSignature = WTF::move(xpiSignature)]() mutable {
            if (auto registry = weakThis.lock())
                registry->complete(identifier, operation, WTF::move(prepared), WTF::move(xpiSignature));
        });
    });
}

void ExtensionPackageRegistryHaiku::complete(uint64_t identifier, uint64_t operation, std::expected<WebExtensionPackageSnapshotHaiku, WebExtensionPackageErrorHaiku>&& prepared, WebExtensionXPISignatureHaiku&& xpiSignature)
{
    ASSERT(RunLoop::isMain());
    ASSERT(m_inFlight);
    --m_inFlight;
    auto request = m_requests.find(identifier);
    if (request == m_requests.end() || request->value.operation != operation)
        return;
    auto target = request->value.target;
    m_requests.remove(request);
    if (!target.IsValid())
        return;
    if (!prepared) {
        auto error = prepared.error() == WebExtensionPackageErrorHaiku::InvalidPath ? B_ENTRY_NOT_FOUND : B_BAD_DATA;
        reply(target, B_WEBKIT_EXTENSION_PACKAGE_PREPARED, identifier, error);
        return;
    }
    RefPtr<API::Error> parseError;
    Ref extension = WebExtension::create(WTF::move(*prepared), parseError);
    SUMMIT_EXTENSION_TIMING("prepare parsed manifest of %s", makeUTF8CString(extension->displayName()).legacyCStringPointer());
    if (parseError) {
        BMessage details;
        details.AddString("description", makeUTF8CString(parseError->localizedDescription()).legacyCStringPointer());
        reply(target, B_WEBKIT_EXTENSION_PACKAGE_PREPARED, identifier, B_BAD_DATA, &details);
        return;
    }
    auto token = WTF::UUID::createVersion4().toString();
    BMessage details;
    status_t error = B_OK;
    auto add = [&](const char* key, const String& value) {
        if (error == B_OK)
            error = details.AddString(key, makeUTF8CString(value).legacyCStringPointer());
    };
    add("token", token);
    add("name", extension->displayName());
    add("version", extension->version());
    add("description", extension->displayDescription());
    add("fingerprint", extension->nativeResourceFingerprint());
    add("verified_crx_id", extension->nativeVerifiedCRXIdentifier());
    // xpi_signature: "verified" (xpi_signer: the add-on ID it was signed
    // for) or "invalid" (xpi_signature_error); absent when unsigned.
    using XPIStatus = WebExtensionXPISignatureHaiku::Status;
    if (xpiSignature.status != XPIStatus::Unsigned) {
        add("xpi_signature", xpiSignature.status == XPIStatus::Verified ? "verified"_s : "invalid"_s);
        add("xpi_signer", String::fromUTF8(xpiSignature.signer.c_str()));
        add("xpi_signature_error", String::fromUTF8(xpiSignature.error.c_str()));
    }
    // Keep the complete parsed manifest available to the installer. WebKit's
    // permission sets omit names it does not recognize; that omission must not
    // hide a package requirement from the host's compatibility/consent UI.
    add("manifest_json", extension->manifestObject()->toJSONString());
    Vector<String> permissions, origins;
    for (auto& permission : extension->requestedPermissions())
        permissions.append(permission);
    // Leave out patterns a broader requested pattern already covers: Privacy
    // Badger's content scripts name 390 Google and Facebook hosts next to
    // <all_urls>, which would otherwise be listed (and granted) one by one.
    auto patterns = copyToVector(extension->allRequestedMatchPatterns());
    for (auto& pattern : patterns) {
        bool covered = std::ranges::any_of(patterns, [&](auto& other) {
            return other.ptr() != pattern.ptr() && other->matchesPattern(pattern) && !pattern->matchesPattern(other);
        });
        if (!covered)
            origins.append(pattern->string());
    }
    std::sort(permissions.begin(), permissions.end(), WTF::codePointCompareLessThan);
    std::sort(origins.begin(), origins.end(), WTF::codePointCompareLessThan);
    for (auto& permission : permissions)
        add("permission", permission);
    for (auto& origin : origins)
        add("origin", origin);
    if (error == B_OK)
        error = details.AddDouble("manifest_version", extension->manifestVersion());
    if (error != B_OK) {
        reply(target, B_WEBKIT_EXTENSION_PACKAGE_PREPARED, identifier, error);
        return;
    }
    // Retain exactly the object described by the reply. No extension code runs
    // during preparation, and caller edits cannot alter the retained snapshot.
    m_prepared.add(token, WTF::move(extension));
    if (auto delivery = reply(target, B_WEBKIT_EXTENSION_PACKAGE_PREPARED, identifier, B_OK, &details); delivery != B_OK) {
        m_prepared.remove(token);
        reply(target, B_WEBKIT_EXTENSION_PACKAGE_PREPARED, identifier, delivery);
    }
}

void ExtensionPackageRegistryHaiku::cancel(uint64_t identifier)
{
    ASSERT(RunLoop::isMain());
    if (!identifier || identifier == std::numeric_limits<uint64_t>::max())
        return;
    auto request = m_requests.find(identifier);
    if (request == m_requests.end())
        return;
    auto target = request->value.target;
    m_requests.remove(request);
    reply(target, B_WEBKIT_EXTENSION_PACKAGE_PREPARED, identifier, B_CANCELED);
}

void ExtensionPackageRegistryHaiku::discard(const String& token, const BMessenger& target, uint64_t identifier)
{
    ASSERT(RunLoop::isMain());
    bool removed = !token.isEmpty() && m_prepared.remove(token);
    if (target.IsValid())
        reply(target, B_WEBKIT_EXTENSION_PACKAGE_DISCARDED, identifier, removed ? B_OK : B_NAME_NOT_FOUND);
}

void ExtensionPackageRegistryHaiku::shutdown()
{
    ASSERT(RunLoop::isMain());
    m_shutdown = true;
    m_actionListener = { };
    auto pending = std::exchange(m_requests, { });
    for (auto& request : pending)
        reply(request.value.target, B_WEBKIT_EXTENSION_PACKAGE_PREPARED, request.key, B_CANCELED);
    auto loaded = std::exchange(m_loaded, { });
    for (auto& entry : loaded) {
        entry.value->setNativeActionChangeHandler(nullptr);
        if (entry.value->isLoaded())
            m_controller->unload(entry.value.get());
    }
    m_prepared.clear();
}

static bool validExtensionIdentity(const std::string& identifier)
{
    if (identifier.empty() || identifier.size() > 255 || identifier == "." || identifier == "..")
        return false;
    // This identity is also a storage-directory component. Support Chrome IDs,
    // Safari bundle identifiers, and Firefox email/brace UUID identifiers.
    return std::ranges::all_of(identifier, [](unsigned char c) {
        return WTF::isASCIIAlphanumeric(c) || c == '.' || c == '-' || c == '_' || c == '@' || c == '{' || c == '}';
    });
}

void ExtensionPackageRegistryHaiku::load(const String& token, const BWebKitExtensionLoadOptions& options, const BWebKitExtensionInstallation& installation, const BMessenger& target, uint64_t identifier)
{
    ASSERT(RunLoop::isMain());
    BMessage details;
    auto uniqueIdentifier = String::fromUTF8(options.uniqueIdentifier);
    auto respond = [&](status_t error, RefPtr<API::Error> reason = nullptr) {
        if (reason)
            details.AddString("description", makeUTF8CString(reason->localizedDescription()).legacyCStringPointer());
        return reply(target, B_WEBKIT_EXTENSION_LOADED, identifier, error, &details);
    };
    auto refuse = [&](const char* description) {
        details.AddString("description", description);
        return reply(target, B_WEBKIT_EXTENSION_LOADED, identifier, B_NOT_ALLOWED, &details);
    };
    if (installation.identifier.empty() != !installation.order
        || (!installation.identifier.empty() && !validExtensionIdentity(installation.identifier))) {
        respond(B_BAD_VALUE);
        return;
    }
    if (installation.order) {
        for (const auto& loaded : m_loaded) {
            if (loaded.value->nativeInstallationOrder() == installation.order
                || loaded.value->nativeInstallationIdentifier() == String::fromUTF8(installation.identifier)) {
                respond(B_NAME_IN_USE);
                return;
            }
        }
    }
    if (!validExtensionIdentity(options.uniqueIdentifier) || token.isEmpty()
        || options.expectedFingerprint.size() != 64 || options.permissions.size() + options.origins.size() > maximumExtensionGrants) {
        respond(B_BAD_VALUE);
        return;
    }
    if (auto error = details.AddString("extension_identifier", options.uniqueIdentifier.c_str()); error != B_OK) {
        respond(error);
        return;
    }
    if (m_shutdown) {
        respond(B_CANCELED);
        return;
    }
    auto found = m_prepared.find(token);
    if (found == m_prepared.end()) {
        respond(B_NAME_NOT_FOUND);
        return;
    }
    Ref extension = found->value.copyRef();
    if (String::fromUTF8(options.expectedFingerprint) != extension->nativeResourceFingerprint()) {
        refuse("The installed package is not the one that was approved.");
        return;
    }
    if (!extension->nativeVerifiedCRXIdentifier().isEmpty() && extension->nativeVerifiedCRXIdentifier() != uniqueIdentifier) {
        refuse("The package is signed for a different extension identifier.");
        return;
    }
    if (m_loaded.contains(uniqueIdentifier)
        || std::ranges::any_of(m_controller->extensionContexts(), [&](auto& context) { return context->uniqueIdentifier() == uniqueIdentifier; })) {
        respond(B_NAME_IN_USE);
        return;
    }
    bool restore = false;
    bool update = false;
    WebExtensionLoadPurposeHaiku purpose;
    switch (options.purpose) {
    case BWebKitExtensionLoadOptions::Purpose::UserApproved:
        purpose = m_privateBrowsing ? WebExtensionLoadPurposeHaiku::PrivateBrowsing : WebExtensionLoadPurposeHaiku::UserInitiated;
        break;
    case BWebKitExtensionLoadOptions::Purpose::BrowserStartup:
        purpose = WebExtensionLoadPurposeHaiku::BrowserStartup;
        restore = true;
        break;
    case BWebKitExtensionLoadOptions::Purpose::BrowserUpdate:
        purpose = WebExtensionLoadPurposeHaiku::BrowserUpdate;
        restore = true;
        break;
    case BWebKitExtensionLoadOptions::Purpose::ExtensionUpdate:
        // A new version in place of the one the host unloaded. The version in
        // the saved state differs, so runtime.onInstalled says "update".
        purpose = WebExtensionLoadPurposeHaiku::UserInitiated;
        restore = true;
        update = true;
        break;
    default:
        respond(B_BAD_VALUE);
        return;
    }
    if (m_privateBrowsing && (!options.allowPrivateBrowsing || restore)) {
        refuse("This extension is not allowed in private windows.");
        return;
    }
    // Origins granted on this load besides the caller's: the package's own
    // requested hosts when a restored installation lost its saved grants.
    std::vector<std::string> recoveredOrigins;
    const char* recovery = nullptr;
    // Grants installed on the context instead of the saved ones.
    bool replacesGrants = !restore;
    String statePath, backupPath;
    if (m_controller->configuration().storageIsPersistent()) {
        auto directory = FileSystem::pathByAppendingComponent(m_controller->configuration().storageDirectory(), uniqueIdentifier);
        statePath = FileSystem::pathByAppendingComponent(directory, WebExtensionContext::stateFileName());
        backupPath = FileSystem::pathByAppendingComponent(directory, "State.backup.json"_s);
    }
    if (restore) {
        // A restored installation may name required manifest permissions that its original
        // consent already covered but an older engine could not provide. Origins never change here.
        if ((!options.origins.empty() && !update) || !m_controller->configuration().storageIsPersistent()) {
            respond(B_BAD_VALUE);
            return;
        }
        for (auto& input : options.permissions) {
            if (!extension->requestedPermissions().contains(String::fromUTF8(input))) {
                refuse("The installation names a permission its package does not request.");
                return;
            }
        }
        auto fingerprint = extension->nativeResourceFingerprint();
        auto belongsToPackage = [&](const JSON::Object& state) {
            return state.getDouble("ResourceFingerprintFormat"_s) == 1 && state.getString("LastSeenResourceFingerprint"_s) == fingerprint;
        };
        auto state = readWebExtensionStateHaiku(statePath);
        if (update) {
            // The saved state is the replaced version's: its grants carry over
            // (restoreNativePermissionState() keeps those this version declares).
            if (!state || (*state)->getString("LastSeenResourceFingerprint"_s).isEmpty()) {
                refuse("There is no saved state of an installed version to update.");
                return;
            }
        } else if (!state || !belongsToPackage(state->get())) {
            // Saved grants for another version of the package do not carry over to this one.
            if (state && !(*state)->getString("LastSeenResourceFingerprint"_s).isEmpty()) {
                refuse("Its saved permissions belong to a different version of the package.");
                return;
            }
            // The saved state is missing or unreadable. A machine reset before the file reached
            // the disk can leave it holding other files' old blocks (a uBlock Origin state on the
            // X399 held 702 bytes of 1Password data). The host's catalog approved exactly this
            // package (the fingerprint checks above), so start it again: from the copy taken at
            // its last good start if there is one, else with the access its installation granted.
            // The damaged file is kept next to it for inspection.
            if (FileSystem::fileExists(statePath))
                FileSystem::moveFile(statePath, FileSystem::pathByAppendingComponent(FileSystem::parentPath(statePath), "State.damaged.json"_s));
            auto backup = readWebExtensionStateHaiku(backupPath);
            if (backup && belongsToPackage(backup->get()) && writeWebExtensionStateHaiku(statePath, backup->get()))
                recovery = "Its saved settings were damaged and have been restored from the copy taken when it last started.";
            else {
                recovery = "Its saved settings were damaged. It was started again with the access approved when it was installed; access granted later has to be granted again.";
                replacesGrants = true;
                // The same origins the installation consent listed and granted (see prepare()).
                auto patterns = copyToVector(extension->allRequestedMatchPatterns());
                for (auto& pattern : patterns) {
                    if (pattern->scheme() == "file"_s && !options.allowFileURLs)
                        continue;
                    bool covered = std::ranges::any_of(patterns, [&](auto& other) {
                        return other.ptr() != pattern.ptr() && other->matchesPattern(pattern) && !pattern->matchesPattern(other);
                    });
                    if (!covered)
                        recoveredOrigins.emplace_back(makeUTF8CString(pattern->string()).legacyCStringPointer());
                }
            }
        }
    }

    WebExtensionContext::PermissionsMap permissions;
    WebExtensionContext::PermissionMatchPatternsMap origins;
    auto allowedPermissions = extension->requestedPermissions().unionWith(extension->optionalPermissions());
    auto allowedOrigins = extension->allRequestedMatchPatterns().unionWith(extension->optionalPermissionMatchPatterns());
    size_t length = 0;
    for (auto* values : { &options.permissions, &options.origins, &std::as_const(recoveredOrigins) }) {
        for (auto& input : *values) {
            if (input.size() > 16384 - length) {
                respond(B_BAD_VALUE);
                return;
            }
            length += input.size();
        }
    }
    for (auto& input : options.permissions) {
        auto name = String::fromUTF8(input);
        if (name.isEmpty() || name.contains('\0') || !allowedPermissions.contains(name)) {
            refuse("The installation names a permission its package does not request.");
            return;
        }
        permissions.set(WTF::move(name), WallTime::infinity());
    }
    auto grantedOrigins = options.origins;
    grantedOrigins.insert(grantedOrigins.end(), recoveredOrigins.begin(), recoveredOrigins.end());
    if (options.permissions.size() + grantedOrigins.size() > maximumExtensionGrants) {
        respond(B_BAD_VALUE);
        return;
    }
    for (auto& input : grantedOrigins) {
        auto text = String::fromUTF8(input);
        RefPtr pattern = text.contains('\0') ? nullptr : WebExtensionMatchPattern::getOrCreate(text);
        if (!pattern || !pattern->isSupported() || (pattern->scheme() == "file"_s && !options.allowFileURLs)
            || !std::ranges::any_of(allowedOrigins, [&](auto& allowed) {
                return allowed->matchesPattern(*pattern, { WebExtensionMatchPattern::Options::IgnorePaths, WebExtensionMatchPattern::Options::AllowFileScheme });
            })) {
            respond(B_NOT_ALLOWED);
            return;
        }
        // Host grants apply to the complete origin, independent of URL paths.
        if (!pattern->matchesAllURLs())
            pattern = WebExtensionMatchPattern::getOrCreate(pattern->scheme(), pattern->host(), "/*"_s);
        origins.set(pattern.releaseNonNull(), WallTime::infinity());
    }
    Ref context = WebExtensionContext::create(extension.copyRef());
    context->setUniqueIdentifier(String { uniqueIdentifier });
    // Keep the origin this installation's website data was written under, so
    // IndexedDB and local storage stay with the extension across restarts.
    m_controller->restoreNativeBaseURL(context.get());
    context->setNativeLoadPurpose(purpose);
    if (!context->setNativeInstallationMetadata(String::fromUTF8(installation.identifier), installation.order)) {
        respond(B_BAD_VALUE);
        return;
    }
    context->setHasAccessToFileURLs(options.allowFileURLs);
    context->setHasAccessToPrivateData(options.allowPrivateBrowsing);
    setWebExtensionUnpackedHaiku(uniqueIdentifier, options.unpacked);
    if (replacesGrants) {
        // Replace both sets even when empty, preventing saved grants from being
        // merged into a fresh host approval by restoreNativePermissionState().
        context->setGrantedPermissions(WTF::move(permissions));
        context->setGrantedPermissionMatchPatterns(WTF::move(origins));
    }
    SUMMIT_EXTENSION_TIMING("load %s starting", options.uniqueIdentifier.c_str());
    auto loaded = m_controller->load(context.get());
    SUMMIT_EXTENSION_TIMING("load %s %s", options.uniqueIdentifier.c_str(), loaded && *loaded ? "done" : "failed");
    if (!loaded || !*loaded) {
        respond(B_ERROR, loaded ? nullptr : loaded.error());
        return;
    }
    if (restore && !permissions.isEmpty()) {
        WebExtensionContext::PermissionsSet upgraded;
        for (auto& name : permissions.keys()) {
            if (!context->grantedPermissions().contains(name) && !context->deniedPermissions().contains(name))
                upgraded.add(name);
        }
        if (!upgraded.isEmpty())
            context->grantPermissions(WTF::move(upgraded));
    }
    if (update && !origins.isEmpty()) {
        // Sites the user approved for the new version.
        WebExtensionContext::MatchPatternSet added;
        for (auto& pattern : origins.keys()) {
            if (!context->grantedPermissionMatchPatterns().contains(pattern))
                added.add(pattern);
        }
        if (!added.isEmpty())
            context->grantPermissionMatchPatterns(WTF::move(added));
    }
    m_loaded.add(uniqueIdentifier, context.copyRef());
    context->setNativeActionChangeHandler(createSharedTask<void(WebExtensionAction&)>([weakThis = weak_from_this()](WebExtensionAction&) {
        if (auto registry = weakThis.lock())
            registry->actionsDidChange();
    }));
    auto error = details.AddString("fingerprint", makeUTF8CString(extension->nativeResourceFingerprint()).legacyCStringPointer());
    if (error == B_OK)
        error = details.AddString("base_url", makeUTF8CString(context->baseURL().string()).legacyCStringPointer());
    if (error == B_OK)
        error = details.AddString("installation_identifier", installation.identifier.c_str());
    if (error == B_OK)
        error = details.AddUInt64("installation_order", installation.order);
    // chrome_url_overrides.newtab (Momentum, Tabliss, ...): the host opens this page for new tabs.
    if (auto newTab = context->overrideNewTabPageURL(); error == B_OK && newTab.isValid())
        error = details.AddString("new_tab_url", makeUTF8CString(newTab.string()).legacyCStringPointer());
    // sidebar_action.default_panel (Firefox's sidebars: Tree Style Tab,
    // Sidebery) or Chrome's side_panel.default_path: the host can show it
    // beside the pages, with its title.
    if (RefPtr manifest = extension->manifestObject(); error == B_OK && manifest) {
        String path, title;
        if (RefPtr sidebar = manifest->getObject("sidebar_action"_s)) {
            path = sidebar->getString("default_panel"_s);
            title = sidebar->getString("default_title"_s);
        } else if (RefPtr panel = manifest->getObject("side_panel"_s))
            path = panel->getString("default_path"_s);
        if (RefPtr localization = context->localization(); localization && !title.isEmpty())
            title = localization->localizedStringForString(title);
        if (title.isEmpty())
            title = extension->displayName();
        URL url { context->baseURL(), path };
        if (!path.isEmpty() && url.isValid() && url.protocol() == context->baseURL().protocol() && url.host() == context->baseURL().host()) {
            error = details.AddString("sidebar_url", makeUTF8CString(url.string()).legacyCStringPointer());
            if (error == B_OK)
                error = details.AddString("sidebar_title", makeUTF8CString(title).legacyCStringPointer());
        }
    }
    // runtime.openOptionsPage's page, for the browser's "Options" items;
    // options_in_tab false asks for the browser's own settings (Firefox's
    // about:addons, Chrome's extension page) rather than a tab.
    if (auto options = context->optionsPageURL(); error == B_OK && options.isValid()) {
        error = details.AddString("options_url", makeUTF8CString(options.string()).legacyCStringPointer());
        if (error == B_OK)
            error = details.AddBool("options_in_tab", context->optionsPageOpensInTabHaiku());
    }
    // The address bar keyword (manifest omnibox.keyword).
    if (RefPtr manifest = extension->manifestObject(); error == B_OK && manifest) {
        if (RefPtr omnibox = manifest->getObject("omnibox"_s)) {
            auto keyword = omnibox->getString("keyword"_s).trim(isASCIIWhitespace<char16_t>);
            if (!keyword.isEmpty() && !keyword.contains(' '))
                error = details.AddString("omnibox_keyword", makeUTF8CString(keyword.left(64)).legacyCStringPointer());
        }
    }
    if (recovery && error == B_OK)
        error = details.AddString("recovered", recovery);
    auto delivered = error == B_OK ? respond(B_OK) : error;
    if (delivered == B_OK) {
        m_prepared.remove(token);
        actionsDidChange();
        // A static theme (Firefox's manifest "theme"): applied as theme.update would.
        if (RefPtr manifest = extension->manifestObject(); manifest && manifest->getObject("theme"_s)) {
            Ref arguments = JSON::Object::create();
            arguments->setObject("theme"_s, *manifest->getObject("theme"_s));
            context->summitUIHaiku("theme.applyStatic"_s, arguments->toJSONString(), [](std::expected<String, WebExtensionError>&&) { });
        }
        if (!statePath.isEmpty()) {
            // Keep a copy of the state this start used, for recovery above. The copy changes
            // only when the state does, so it is usually long on the disk when a reset comes.
            m_queue->dispatch([statePath = statePath.isolatedCopy(), backupPath = backupPath.isolatedCopy(),
                fingerprint = extension->nativeResourceFingerprint().isolatedCopy()] {
                auto state = readWebExtensionStateHaiku(statePath);
                if (!state || (*state)->getDouble("ResourceFingerprintFormat"_s) != 1
                    || (*state)->getString("LastSeenResourceFingerprint"_s) != fingerprint)
                    return;
                auto json = (*state)->toJSONString();
                if (auto backup = readWebExtensionStateHaiku(backupPath); backup && (*backup)->toJSONString() == json)
                    return;
                if (auto written = writeWebExtensionStateHaiku(backupPath, state->get()); !written)
                    std::fprintf(stderr, "Summit extension state: cannot keep a copy (%u)\n", static_cast<unsigned>(written.error()));
            });
        }
        return;
    }
    // If the host cannot receive the activation receipt, restore the prepared
    // token and remove the new runtime rather than losing track of it.
    auto unloaded = m_controller->unload(context.get());
    if (unloaded && *unloaded)
        m_loaded.remove(uniqueIdentifier);
    actionsDidChange();
    respond(delivered);
}

RefPtr<API::PageConfiguration> ExtensionPackageRegistryHaiku::viewConfiguration(const String& extensionIdentifier) const
{
    ASSERT(RunLoop::isMain());
    auto found = m_loaded.find(extensionIdentifier);
    if (m_shutdown || found == m_loaded.end() || !found->value->isLoaded())
        return nullptr;
    return found->value->webViewConfiguration(WebExtensionContext::WebViewPurpose::Tab);
}

Vector<Ref<WebExtensionContext>> ExtensionPackageRegistryHaiku::loadedContexts() const
{
    ASSERT(RunLoop::isMain());
    Vector<Ref<WebExtensionContext>> result;
    if (m_shutdown)
        return result;
    for (auto& context : m_loaded.values()) {
        if (context->isLoaded())
            result.append(context);
    }
    return result;
}

void ExtensionPackageRegistryHaiku::unload(const String& extensionIdentifier, const BMessenger& target, uint64_t identifier)
{
    ASSERT(RunLoop::isMain());
    BMessage details;
    details.AddString("extension_identifier", makeUTF8CString(extensionIdentifier).legacyCStringPointer());
    auto found = extensionIdentifier.isEmpty() ? m_loaded.end() : m_loaded.find(extensionIdentifier);
    if (found == m_loaded.end()) {
        reply(target, B_WEBKIT_EXTENSION_UNLOADED, identifier, B_NAME_NOT_FOUND, &details);
        return;
    }
    Ref context = found->value.copyRef();
    auto result = m_controller->unload(context.get());
    if (result && *result) {
        context->setNativeActionChangeHandler(nullptr);
        m_loaded.remove(extensionIdentifier);
        reply(target, B_WEBKIT_EXTENSION_UNLOADED, identifier, B_OK, &details);
        actionsDidChange();
        return;
    }
    if (!result && result.error())
        details.AddString("description", makeUTF8CString(result.error()->localizedDescription()).legacyCStringPointer());
    reply(target, B_WEBKIT_EXTENSION_UNLOADED, identifier, B_ERROR, &details);
}

status_t ExtensionPackageRegistryHaiku::setActionListener(const BMessenger& listener)
{
    ASSERT(RunLoop::isMain());
    if (m_shutdown)
        return B_CANCELED;
    if (listener.IsValid() && !listener.IsTargetLocal())
        return B_BAD_VALUE;
    m_actionListener = listener;
    actionsDidChange();
    return B_OK;
}

void ExtensionPackageRegistryHaiku::actionsDidChange()
{
    ASSERT(RunLoop::isMain());
    if (!m_shutdown && m_actionListener.IsValid()) {
        BMessage changed(B_WEBKIT_EXTENSION_ACTIONS_CHANGED);
        m_actionListener.SendMessage(&changed, static_cast<BHandler*>(nullptr), 0);
    }
}

void ExtensionPackageRegistryHaiku::actions(const BMessenger& owner, const BMessenger& target, uint64_t identifier)
{
    ASSERT(RunLoop::isMain());
    if (m_shutdown) {
        reply(target, B_WEBKIT_EXTENSION_ACTIONS, identifier, B_CANCELED);
        return;
    }
    auto windows = m_controller->nativeBrowserTabs()->windows();
    auto window = std::ranges::find_if(windows, [&](auto& entry) { return entry.messenger == owner; });
    if (!owner.IsValid() || window == windows.end() || !window->activePage) {
        reply(target, B_WEBKIT_EXTENSION_ACTIONS, identifier, B_NAME_NOT_FOUND);
        return;
    }
    BMessage details;
    status_t error = B_OK;
    auto started = system_time();
    int rendered = 0;
    Vector<String> identities;
    for (auto& entry : m_loaded)
        identities.append(entry.key);
    std::sort(identities.begin(), identities.end(), WTF::codePointCompareLessThan);
    for (auto& identity : identities) {
        RefPtr context = m_loaded.get(identity);
        if (!context || !context->isLoaded())
            continue;
        auto& extension = context->extension();
        // A page action is its own button (Firefox's address bar button),
        // after the extension's toolbar button if it has one too.
        bool hasPageAction = context->hasPageActionHaiku();
        bool hasToolbarAction = extension.hasAction() || extension.hasBrowserAction();
        if (!hasToolbarAction && !hasPageAction)
            continue;
        RefPtr tab = context->getOrCreateNativeTab(*window->activePage);
        if (!tab || !tab->isValid() || !tab->extensionHasAccess())
            continue;
        for (bool pageAction : { false, true }) {
            if ((pageAction && !hasPageAction) || (!pageAction && !hasToolbarAction))
                continue;
            Ref action = pageAction ? context->getOrCreatePageAction(tab.get()) : context->getOrCreateAction(tab.get());
            BMessage item;
            auto add = [&](const char* key, const String& value) {
                if (error == B_OK)
                    error = item.AddString(key, makeUTF8CString(value).legacyCStringPointer());
            };
            add("extension_identifier", identity);
            add("name", extension.displayName().left(512));
            add("title", action->label().left(512));
            add("badge", action->badgeText().left(64));
            if (error == B_OK)
                error = item.AddUInt32("badge_background_rgba", action->badgeBackgroundColor());
            if (error == B_OK)
                error = item.AddUInt32("badge_text_rgba", action->badgeTextColor());
            if (error == B_OK)
                error = item.AddUInt64("load_identifier", context->privilegedIdentifier().toUInt64());
            if (error == B_OK)
                error = item.AddUInt64("page_identifier", window->activePage->toUInt64());
            if (error == B_OK)
                error = item.AddBool("enabled", pageAction || action->isEnabled());
            if (error == B_OK)
                error = item.AddBool("has_popup", action->presentsPopup());
            if (error == B_OK && pageAction)
                error = item.AddBool("page_action", true);
            if (error == B_OK && pageAction)
                error = item.AddBool("shown", action->isEnabled());
            // Firefox's page_action.pinned: false keeps it out of the address
            // bar, in the page actions' menu.
            if (RefPtr manifest = extension.manifestObject(); error == B_OK && pageAction && manifest && manifest->getObject("page_action"_s))
                error = item.AddBool("pinned", manifest->getObject("page_action"_s)->getBoolean("pinned"_s).value_or(true));
            if (auto options = context->optionsPageURL(); error == B_OK && options.isValid()) {
                error = item.AddString("options_url", makeUTF8CString(options.string()).legacyCStringPointer());
                if (error == B_OK)
                    error = item.AddBool("options_in_tab", context->optionsPageOpensInTabHaiku());
            }
            // icon_bgra is the 16 pixel icon; icon_bgra_32 the same icon for a
            // screen drawn at twice the density, from the extension's larger art.
            for (auto [dimension, key] : { std::pair { 16, "icon_bgra" }, std::pair { 32, "icon_bgra_32" } }) {
                RefPtr icon = action->icon({ static_cast<float>(dimension), static_cast<float>(dimension) });
                if (!icon)
                    continue;
                RefPtr buffer = WebCore::ImageBuffer::create({ static_cast<float>(dimension), static_cast<float>(dimension) }, WebCore::RenderingMode::Unaccelerated,
                    WebCore::RenderingPurpose::DOM, 1, WebCore::ColorSpace::SRGB(), WebCore::PixelFormat::BGRA8);
                if (!buffer)
                    continue;
                icon->paint(buffer->context(), { 0, 0, static_cast<float>(dimension), static_cast<float>(dimension) });
                auto pixels = buffer->getPixelBuffer({ WebCore::AlphaPremultiplication::Unpremultiplied, WebCore::PixelFormat::BGRA8, WebCore::ColorSpace::SRGB() }, { 0, 0, dimension, dimension });
                if (error == B_OK && pixels && pixels->bytes().size() == static_cast<size_t>(dimension * dimension * 4))
                    error = item.AddData(key, B_RAW_TYPE, pixels->bytes().data(), pixels->bytes().size());
            }
            if (error == B_OK)
                error = details.AddMessage("action", &item);
            if (error != B_OK)
                break;
            ++rendered;
        }
        if (error != B_OK)
            break;
    }
    SUMMIT_EXTENSION_TIMING("toolbar actions of %d extensions made in %.1f ms", rendered, (system_time() - started) / 1000.0);
    reply(target, B_WEBKIT_EXTENSION_ACTIONS, identifier, error, error == B_OK ? &details : nullptr);
}

void ExtensionPackageRegistryHaiku::activateAction(const String& identity, const BMessenger& owner, uint64_t loadIdentifier,
    uint64_t pageIdentifier, const BMessenger& target, uint64_t identifier, bool pageAction, const String& clickDataJSON)
{
    ASSERT(RunLoop::isMain());
    BMessage details;
    details.AddString("extension_identifier", makeUTF8CString(identity).legacyCStringPointer());
    auto respond = [&](status_t error) { reply(target, B_WEBKIT_EXTENSION_ACTION_ACTIVATED, identifier, error, &details); };
    RefPtr context = m_loaded.get(identity);
    if (m_shutdown || !context || !context->isLoaded() || context->privilegedIdentifier().toUInt64() != loadIdentifier) {
        respond(B_CANCELED);
        return;
    }
    auto registry = m_controller->nativeBrowserTabs();
    auto windows = registry->windows();
    auto window = std::ranges::find_if(windows, [&](auto& entry) { return entry.messenger == owner; });
    if (!owner.IsValid() || window == windows.end() || !window->activePage || window->activePage->toUInt64() != pageIdentifier
        || registry->focusedWindow() != window->identifier) {
        respond(B_CANCELED);
        return;
    }
    RefPtr tab = context->getOrCreateNativeTab(*window->activePage);
    auto& extension = context->extension();
    if (pageAction) {
        if (!tab || !tab->isValid() || !tab->extensionHasAccess() || !context->hasPageActionHaiku() || !context->getPageAction(tab.get())->isEnabled()) {
            respond(B_NOT_ALLOWED);
            return;
        }
        context->performPageActionHaiku(*tab, clickDataJSON);
        respond(B_OK);
        return;
    }
    if (!tab || !tab->isValid() || !tab->extensionHasAccess()
        || !(extension.hasAction() || extension.hasBrowserAction() || extension.hasPageAction())
        || !context->getAction(tab.get())->isEnabled()) {
        respond(B_NOT_ALLOWED);
        return;
    }
    context->setPendingActionClickDataHaiku(clickDataJSON);
    SUMMIT_EXTENSION_TIMING("action %s activated by the browser", makeUTF8CString(identity).legacyCStringPointer());
    context->performAction(tab.get(), WebExtensionContext::UserTriggered::Yes);
    respond(B_OK);
}

static status_t addExtensionMenuEntriesHaiku(BMessage& into, const Vector<ExtensionMenuEntryHaiku>& entries)
{
    status_t error = B_OK;
    for (const auto& entry : entries) {
        BMessage item;
        if (entry.separator)
            error = item.AddBool("separator", true);
        else {
            item.AddString("title", makeUTF8CString(entry.title.left(512)).legacyCStringPointer());
            item.AddBool("enabled", entry.enabled);
            item.AddBool("checkable", entry.checkable);
            item.AddBool("checked", entry.checked);
            item.AddBool("radio", entry.radio);
            if (!entry.iconBGRA.isEmpty())
                item.AddData("icon_bgra", B_RAW_TYPE, entry.iconBGRA.span().data(), entry.iconBGRA.size());
            if (!entry.children.isEmpty())
                error = addExtensionMenuEntriesHaiku(item, entry.children);
            else
                item.AddUInt64("token", entry.token);
        }
        if (error == B_OK)
            error = into.AddMessage("item", &item);
        if (error != B_OK)
            break;
    }
    return error;
}

void ExtensionPackageRegistryHaiku::extensionMenu(const String& identity, const String& menuContext, std::optional<WebPageProxyIdentifier> tab, bool pageAction,
    const String& bookmarkIdentifier, const BMessenger& target, uint64_t identifier)
{
    ASSERT(RunLoop::isMain());
    if (m_shutdown) {
        reply(target, B_WEBKIT_EXTENSION_MENU, identifier, B_CANCELED);
        return;
    }
#if ENABLE(CONTEXT_MENUS)
    // The menu's onShown goes to the extensions; onHidden when it closes.
    auto shown = std::exchange(m_menuShown, { });
    fireExtensionMenusHiddenHaiku(WTF::move(shown));
    BMessage details;
    status_t error = B_OK;
    for (auto& menu : extensionMenusForBrowserHaiku(m_controller, identity, menuContext, tab, pageAction, bookmarkIdentifier, &m_menuShown)) {
        BMessage extension;
        extension.AddString("extension_identifier", makeUTF8CString(menu.extensionIdentifier).legacyCStringPointer());
        extension.AddString("name", makeUTF8CString(menu.extensionName.left(512)).legacyCStringPointer());
        error = addExtensionMenuEntriesHaiku(extension, menu.entries);
        if (error == B_OK)
            error = details.AddMessage("menu", &extension);
        if (error != B_OK)
            break;
    }
    reply(target, B_WEBKIT_EXTENSION_MENU, identifier, error, error == B_OK ? &details : nullptr);
#else
    UNUSED_PARAM(identity);
    UNUSED_PARAM(menuContext);
    UNUSED_PARAM(tab);
    UNUSED_PARAM(pageAction);
    UNUSED_PARAM(bookmarkIdentifier);
    reply(target, B_WEBKIT_EXTENSION_MENU, identifier, B_NOT_SUPPORTED);
#endif
}

void ExtensionPackageRegistryHaiku::extensionMenuClosed()
{
    ASSERT(RunLoop::isMain());
#if ENABLE(CONTEXT_MENUS)
    fireExtensionMenusHiddenHaiku(std::exchange(m_menuShown, { }));
#endif
}

void ExtensionPackageRegistryHaiku::uiEvent(const String& identity, const String& event, const String& json, std::optional<WebPageProxyIdentifier> tab)
{
    ASSERT(RunLoop::isMain());
    if (m_shutdown)
        return;
    for (auto& entry : m_loaded) {
        if (!identity.isEmpty() && entry.key != identity)
            continue;
        Ref context = entry.value;
        if (context->isLoaded())
            context->nativeUIEventHaiku(event, json, tab);
    }
}

void ExtensionPackageRegistryHaiku::setPrivateAccess(const String& identity, bool allowed)
{
    ASSERT(RunLoop::isMain());
    RefPtr context = m_loaded.get(identity);
    if (m_shutdown || !context || !context->isLoaded() || context->hasAccessToPrivateData() == allowed)
        return;
    context->setHasAccessToPrivateData(allowed);
    // Private windows show or drop the extension's action.
    actionsDidChange();
}

void ExtensionPackageRegistryHaiku::preloadAction(const String& identity, const BMessenger& owner, uint64_t loadIdentifier, uint64_t pageIdentifier)
{
    ASSERT(RunLoop::isMain());
    RefPtr context = m_loaded.get(identity);
    if (m_shutdown || !context || !context->isLoaded() || context->privilegedIdentifier().toUInt64() != loadIdentifier)
        return;
    auto registry = m_controller->nativeBrowserTabs();
    auto windows = registry->windows();
    auto window = std::ranges::find_if(windows, [&](auto& entry) { return entry.messenger == owner; });
    if (!owner.IsValid() || window == windows.end() || !window->activePage || window->activePage->toUInt64() != pageIdentifier
        || registry->focusedWindow() != window->identifier)
        return;
    RefPtr tab = context->getOrCreateNativeTab(*window->activePage);
    if (!tab || !tab->isValid())
        return;
    ExtensionActionPopupHaiku::preload(*context, *tab);
}

void ExtensionPackageRegistryHaiku::notificationClicked(const String& identity, const String& notification, std::optional<uint64_t> button)
{
    ASSERT(RunLoop::isMain());
    RefPtr context = m_loaded.get(identity);
    if (m_shutdown || !context || !context->isLoaded() || notification.isEmpty() || !context->hasPermission(WebExtensionPermission::notifications()))
        return;
    auto type = button ? WebExtensionEventListenerType::NotificationsOnButtonClicked : WebExtensionEventListenerType::NotificationsOnClicked;
    auto loadIdentifier = context->privilegedIdentifier();
    // An event page that went to sleep is started again for it.
    context->wakeUpBackgroundContentIfNecessaryToFireEvents({ type }, [context, type, notification, button, loadIdentifier] {
        if (!context->isLoaded() || context->privilegedIdentifier() != loadIdentifier)
            return;
        context->sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchNotificationsEventHaiku(type, notification, button.value_or(0)));
    });
}

void ExtensionPackageRegistryHaiku::notificationClosed(const String& identity, const String& notification, bool byUser)
{
    ASSERT(RunLoop::isMain());
    RefPtr context = m_loaded.get(identity);
    if (m_shutdown || !context)
        return;
    // The extension's notification list is the UI process's (WebExtensionContextUIHaiku.cpp).
    context->notificationClosedHaiku(notification, byUser);
}

void ExtensionPackageRegistryHaiku::commands(const BMessenger& target, uint64_t identifier)
{
    ASSERT(RunLoop::isMain());
    if (m_shutdown) {
        reply(target, B_WEBKIT_EXTENSION_COMMANDS, identifier, B_CANCELED);
        return;
    }
    BMessage details;
    status_t error = B_OK;
    for (auto& entry : m_loaded) {
        Ref context = entry.value;
        if (!context->isLoaded())
            continue;
        Ref extension = context->extension();
        HashMap<String, String> suggested;
        for (auto& data : extension->commands())
            suggested.set(data.identifier, webExtensionCommandShortcutString(data.activationKey, data.modifierFlags));
        for (auto& command : context->commands()) {
            BMessage item;
            item.AddString("extension_identifier", makeUTF8CString(entry.key).legacyCStringPointer());
            item.AddString("extension_name", makeUTF8CString(extension->displayName()).legacyCStringPointer());
            item.AddString("name", makeUTF8CString(command->identifier()).legacyCStringPointer());
            item.AddString("description", makeUTF8CString(command->description()).legacyCStringPointer());
            item.AddString("shortcut", makeUTF8CString(command->shortcutString()).legacyCStringPointer());
            item.AddString("suggested_shortcut", makeUTF8CString(suggested.get(command->identifier())).legacyCStringPointer());
            if (error == B_OK)
                error = details.AddMessage("command", &item);
        }
    }
    reply(target, B_WEBKIT_EXTENSION_COMMANDS, identifier, error, &details);
}

void ExtensionPackageRegistryHaiku::performCommand(const String& identity, const String& name, const BMessenger& owner)
{
    ASSERT(RunLoop::isMain());
    RefPtr context = m_loaded.get(identity);
    if (m_shutdown || !context || !context->isLoaded())
        return;
    RefPtr command = context->command(name);
    if (!command)
        return;
    // As for the action's button: the focused window's active page.
    auto registry = m_controller->nativeBrowserTabs();
    auto windows = registry->windows();
    auto window = std::ranges::find_if(windows, [&](auto& entry) { return entry.messenger == owner; });
    if (!owner.IsValid() || window == windows.end() || !window->activePage || registry->focusedWindow() != window->identifier)
        return;
    RefPtr tab = context->getOrCreateNativeTab(*window->activePage);
    if (!tab || !tab->isValid() || !tab->extensionHasAccess())
        return;
    if (command->isActionCommand() && !context->getAction(tab.get())->isEnabled())
        return;
    SUMMIT_EXTENSION_TIMING("command %s of %s performed by the browser", makeUTF8CString(name).legacyCStringPointer(), makeUTF8CString(identity).legacyCStringPointer());
    context->performCommand(*command, tab.get(), WebExtensionContext::UserTriggered::Yes);
}

void ExtensionPackageRegistryHaiku::setCommandShortcut(const String& identity, const String& name, const std::optional<String>& shortcut,
    const BMessenger& target, uint64_t identifier)
{
    ASSERT(RunLoop::isMain());
    auto respond = [target, identifier](status_t error, const String& description = { }) {
        if (!target.IsValid())
            return;
        BMessage details;
        if (!description.isEmpty())
            details.AddString("description", makeUTF8CString(description).legacyCStringPointer());
        reply(target, B_WEBKIT_EXTENSION_COMMANDS, identifier, error, &details);
    };
    RefPtr context = m_loaded.get(identity);
    if (m_shutdown || !context || !context->isLoaded() || !context->command(name)) {
        respond(B_NAME_NOT_FOUND);
        return;
    }
    context->setCommandShortcutHaiku(name, shortcut, [respond](std::expected<void, WebExtensionError>&& result) {
        if (result)
            respond(B_OK);
        else
            respond(B_BAD_VALUE, result.error());
    });
}

// Package cache entries (WebExtensionPackageSnapshotHaiku.cpp) whose record names archive.
static void removePackageCacheEntriesHaiku(const String& archive)
{
    auto cache = webExtensionPackageCacheDirectoryHaiku();
    if (cache.isEmpty() || archive.isEmpty())
        return;
    auto canonical = canonicalWebExtensionPathHaiku(archive);
    for (auto& name : FileSystem::listDirectory(cache)) {
        auto entry = FileSystem::pathByAppendingComponent(cache, name);
        auto record = FileSystem::readEntireFile(FileSystem::pathByAppendingComponent(entry, "record"_s));
        if (!record || record->size() > 65536)
            continue;
        auto lines = String::fromUTF8(byteCast<char8_t>(record->span())).split('\n');
        if (lines.size() < 2 || lines[0] != "Kunanyi-WebExtension-PackageCache-v1"_s || (lines[1] != archive && lines[1] != canonical))
            continue;
        FileSystem::deleteNonEmptyDirectory(entry);
        SUMMIT_EXTENSION_TIMING("removed package cache entry %s", makeUTF8CString(name).legacyCStringPointer());
    }
}

void ExtensionPackageRegistryHaiku::removeData(const String& identity, const String& package, const BMessenger& target, uint64_t identifier)
{
    ASSERT(RunLoop::isMain());
    BMessage details;
    details.AddString("extension_identifier", makeUTF8CString(identity).legacyCStringPointer());
    auto respond = [target, identifier, details](status_t error) mutable {
        reply(target, B_WEBKIT_EXTENSION_DATA_REMOVED, identifier, error, &details);
    };
    if (m_shutdown) {
        respond(B_CANCELED);
        return;
    }
    if (!validExtensionIdentity(makeUTF8CString(identity).legacyCStringPointer())) {
        respond(B_BAD_VALUE);
        return;
    }
    if (m_loaded.contains(identity)
        || std::ranges::any_of(m_controller->extensionContexts(), [&](auto& context) { return context->uniqueIdentifier() == identity; })) {
        respond(B_BUSY);
        return;
    }
    String directory, origin, host;
    if (m_controller->configuration().storageIsPersistent()) {
        directory = FileSystem::pathByAppendingComponent(m_controller->configuration().storageDirectory(), identity);
        // The origin its pages had: local storage, IndexedDB and the rest are kept under it.
        URL baseURL;
        if (WebExtensionContext::readLastBaseURLFromState(FileSystem::pathByAppendingComponent(directory, WebExtensionContext::stateFileName()), baseURL)
            && WebExtensionContext::isURLForAnyExtension(baseURL)) {
            origin = baseURL.protocolHostAndPort().convertToASCIILowercase();
            host = baseURL.host().toString().convertToASCIILowercase();
        }
    }
    // The files go on the worker once the website data is gone.
    auto removeFiles = [queue = m_queue, directory = directory.isolatedCopy(), package = package.isolatedCopy(), respond = WTF::move(respond)]() mutable {
        queue->dispatch([directory = WTF::move(directory), package = WTF::move(package), respond = WTF::move(respond)]() mutable {
            bool removed = directory.isEmpty() || FileSystem::fileType(directory) != FileSystem::FileType::Directory
                || FileSystem::deleteNonEmptyDirectory(directory);
            removePackageCacheEntriesHaiku(package);
            RunLoop::mainSingleton().dispatch([respond = WTF::move(respond), removed]() mutable {
                respond(removed ? B_OK : B_IO_ERROR);
            });
        });
    };
    if (origin.isEmpty()) {
        removeFiles();
        return;
    }
    Ref store = m_controller->configuration().defaultWebsiteDataStore();
    auto types = webExtensionWebsiteDataTypes();
    store->fetchData(types, { WebsiteDataFetchOption::IncludeAllOrigins }, [store, types, origin, host, removeFiles = WTF::move(removeFiles)](Vector<WebsiteDataRecord> records) mutable {
        Vector<WebsiteDataRecord> matching;
        for (auto& record : records) {
            WebsiteDataRecord match;
            for (auto& recordOrigin : record.origins) {
                if (recordOrigin.toURL().protocolHostAndPort().convertToASCIILowercase() == origin)
                    match.origins.add(recordOrigin);
            }
            if (!host.isEmpty() && record.cookieHostNames.contains(host))
                match.cookieHostNames.add(host);
            if (match.origins.isEmpty() && match.cookieHostNames.isEmpty())
                continue;
            match.types = record.types;
            matching.append(WTF::move(match));
        }
        if (matching.isEmpty()) {
            removeFiles();
            return;
        }
        store->removeData(types, matching, [removeFiles = WTF::move(removeFiles)]() mutable {
            removeFiles();
        });
    });
}

} // namespace WebKit
#endif
