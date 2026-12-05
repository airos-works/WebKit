/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "WebExtensionContext.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "WebExtension.h"
#include "WebExtensionMessagePort.h"
#include "WebExtensionPackageFamilyHaiku.h"
#include "WebExtensionPermission.h"
#include "WebExtensionUtilities.h"
#if PLATFORM(HAIKU)
#include <FindDirectory.h>
#endif
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wtf/FileSystem.h>
#include <wtf/JSONValues.h>
#include <wtf/Lock.h>
#include <wtf/RunLoop.h>
#include <wtf/Threading.h>
#include <wtf/WorkQueue.h>
#include <wtf/text/MakeString.h>

extern char** environ;

// Native messaging hosts, as in Chrome and Firefox: a JSON manifest names the
// host's program, which Summit starts with pipes for its standard input and
// output. Each message is a 32-bit length in native byte order followed by
// that many bytes of UTF-8 JSON. Manifests are <name>.json: on air/OS in
// Summit/NativeMessagingHosts under the user's settings and the user's and
// system's data directories (packaged and non-packaged); on Linux in Summit's
// directories and Chrome's or Firefox's (nativeHostDirectories).

namespace WebKit {

// Chrome's limit for a message from the host; messages to it are capped too.
static constexpr uint32_t maximumMessageFromHost = 1024 * 1024;
static constexpr size_t maximumMessageToHost = 64 * 1024 * 1024;

static String nativeHostErrorText(const String& applicationID)
{
    // Extension script may only see printable text it supplied itself.
    auto name = applicationID.contains('\0') ? emptyString() : applicationID.left(256);
    return makeString("No such native application "_s, name);
}

static bool isValidNativeHostName(const String& name)
{
    if (name.isEmpty() || name.length() > 255 || name.startsWith('.') || name.endsWith('.') || name.contains(".."_s))
        return false;
    return name.containsOnly<[](char16_t c) { return isASCIIAlphanumeric(c) || c == '_' || c == '.'; }>();
}

struct NativeHostLaunchHaiku {
    String program;
    Vector<String> arguments;
};

// Where hosts' manifests are looked for: a directory, and which of the
// manifests' lists of allowed extensions counts there (Chrome's
// allowed_origins, Firefox's allowed_extensions, or either for Summit's own).
enum class NativeHostManifestFormat : uint8_t { Chrome, Firefox, Either };
struct NativeHostDirectory {
    String path;
    NativeHostManifestFormat format;
};

static Vector<NativeHostDirectory> nativeHostDirectories(WebExtensionPackageFamily family)
{
    Vector<NativeHostDirectory> directories;
#if PLATFORM(HAIKU)
    UNUSED_PARAM(family);
    static constexpr std::array haikuDirectories { B_USER_SETTINGS_DIRECTORY, B_USER_NONPACKAGED_DATA_DIRECTORY, B_USER_DATA_DIRECTORY,
        B_SYSTEM_NONPACKAGED_DATA_DIRECTORY, B_SYSTEM_DATA_DIRECTORY };
    for (auto directory : haikuDirectories) {
        char base[B_PATH_NAME_LENGTH];
        if (find_directory(directory, -1, false, base, sizeof(base)) == B_OK)
            directories.append({ makeString(String::fromUTF8(base), "/Summit/NativeMessagingHosts"_s), NativeHostManifestFormat::Either });
    }
#elif OS(ANDROID)
    // Android runs no native messaging hosts: apps cannot start other programs.
    UNUSED_PARAM(family);
#else
    // Linux: where Chrome, Chromium and Firefox look, as the hosts' installers
    // (KeePassXC, 1Password, Bitwarden, browserpass) put their manifests there,
    // after Summit's own directories. A package looks in its browser's
    // directories, with that browser's manifest format; one of neither
    // browser looks in both.
    auto environment = [](const char* name) {
        const char* value = getenv(name);
        return value && *value == '/' ? String::fromUTF8(value) : String();
    };
    auto home = environment("HOME");
    auto config = environment("XDG_CONFIG_HOME");
    if (config.isEmpty() && !home.isEmpty())
        config = makeString(home, "/.config"_s);
    if (!config.isEmpty())
        directories.append({ makeString(config, "/summit/NativeMessagingHosts"_s), NativeHostManifestFormat::Either });
    directories.append({ "/etc/summit/native-messaging-hosts"_s, NativeHostManifestFormat::Either });
    if (family != WebExtensionPackageFamily::Firefox) {
        if (!config.isEmpty()) {
            directories.append({ makeString(config, "/google-chrome/NativeMessagingHosts"_s), NativeHostManifestFormat::Chrome });
            directories.append({ makeString(config, "/chromium/NativeMessagingHosts"_s), NativeHostManifestFormat::Chrome });
        }
        directories.append({ "/etc/opt/chrome/native-messaging-hosts"_s, NativeHostManifestFormat::Chrome });
        directories.append({ "/etc/chromium/native-messaging-hosts"_s, NativeHostManifestFormat::Chrome });
    }
    if (family != WebExtensionPackageFamily::Chrome) {
        if (!home.isEmpty())
            directories.append({ makeString(home, "/.mozilla/native-messaging-hosts"_s), NativeHostManifestFormat::Firefox });
        for (auto path : { "/usr/lib/mozilla/native-messaging-hosts"_s, "/usr/lib64/mozilla/native-messaging-hosts"_s, "/usr/share/mozilla/native-messaging-hosts"_s })
            directories.append({ path, NativeHostManifestFormat::Firefox });
    }
#endif
    return directories;
}

// The host's manifest, if one allows this extension.
static std::optional<NativeHostLaunchHaiku> findNativeHostHaiku(WebExtensionContext& context, const String& name)
{
    if (!isValidNativeHostName(name))
        return std::nullopt;
    auto directories = nativeHostDirectories(webExtensionPackageFamily(context.uniqueIdentifier()));
    if (directories.isEmpty())
        return std::nullopt;
    // The extension as Chrome (its origin) and Firefox (its add-on ID) name it.
    auto origin = makeString(context.baseURL().protocol(), "://"_s, context.baseURL().host(), '/');
    String geckoID;
    if (RefPtr manifest = protect(context.extension())->manifestObject()) {
        for (auto key : { "browser_specific_settings"_s, "applications"_s }) {
            if (RefPtr settings = manifest->getObject(key); settings && geckoID.isEmpty()) {
                if (RefPtr gecko = settings->getObject("gecko"_s))
                    geckoID = gecko->getString("id"_s);
            }
        }
    }
    for (auto& directory : directories) {
        auto path = makeString(directory.path, '/', name, ".json"_s);
        auto contents = FileSystem::readEntireFile(path);
        if (!contents || contents->size() > 1024 * 1024)
            continue;
        RefPtr value = JSON::Value::parseJSON(String::fromUTF8(contents->span()));
        RefPtr manifest = value ? value->asObject() : nullptr;
        if (!manifest || manifest->getString("name"_s) != name || manifest->getString("type"_s) != "stdio"_s)
            continue;
        auto program = manifest->getString("path"_s);
        if (program.isEmpty())
            continue;
        if (!program.startsWith('/'))
            program = FileSystem::pathByAppendingComponent(FileSystem::parentPath(path), program);
        auto allowed = [&](ASCIILiteral key, const String& identity) {
            RefPtr list = manifest->getArray(key);
            if (!list || identity.isEmpty())
                return false;
            for (auto& entry : *list) {
                if (entry->asString() == identity)
                    return true;
            }
            return false;
        };
        bool chromeFormat = directory.format != NativeHostManifestFormat::Firefox;
        bool firefoxFormat = directory.format != NativeHostManifestFormat::Chrome;
        // Chrome passes the caller's origin; Firefox the manifest and the add-on ID.
        if (chromeFormat && allowed("allowed_origins"_s, origin))
            return NativeHostLaunchHaiku { program, { origin } };
        if (firefoxFormat && allowed("allowed_extensions"_s, geckoID))
            return NativeHostLaunchHaiku { program, { path, geckoID } };
        if (firefoxFormat && allowed("allowed_extensions"_s, context.uniqueIdentifier()))
            return NativeHostLaunchHaiku { program, { path, context.uniqueIdentifier() } };
        // The first manifest found for a name decides, as in Chrome.
        return std::nullopt;
    }
    return std::nullopt;
}

// A running host. Messages and its exit are reported on the main thread.
class NativeMessagingHostHaiku : public ThreadSafeRefCounted<NativeMessagingHostHaiku> {
public:
    using MessageHandler = Function<void(String&&)>;
    using ExitHandler = Function<void(String&&)>;

    static RefPtr<NativeMessagingHostHaiku> launch(const NativeHostLaunchHaiku& launch)
    {
        int input[2], output[2];
        if (pipe(input))
            return nullptr;
        if (pipe(output)) {
            close(input[0]);
            close(input[1]);
            return nullptr;
        }
        // The browser's ends stay out of the host and of other programs.
        fcntl(input[1], F_SETFD, FD_CLOEXEC);
        fcntl(output[0], F_SETFD, FD_CLOEXEC);
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, input[0], STDIN_FILENO);
        posix_spawn_file_actions_adddup2(&actions, output[1], STDOUT_FILENO);
        posix_spawn_file_actions_addclose(&actions, input[0]);
        posix_spawn_file_actions_addclose(&actions, output[1]);
        auto program = makeUTF8CString(launch.program);
        Vector<UTF8CString> arguments { program };
        for (auto& argument : launch.arguments)
            arguments.append(makeUTF8CString(argument));
        Vector<char*> argv;
        for (auto& argument : arguments)
            argv.append(const_cast<char*>(argument.legacyCStringPointer()));
        argv.append(nullptr);
        pid_t pid = -1;
        int result = posix_spawn(&pid, program.legacyCStringPointer(), &actions, nullptr, argv.mutableSpan().data(), environ);
        posix_spawn_file_actions_destroy(&actions);
        close(input[0]);
        close(output[1]);
        if (result) {
            close(input[1]);
            close(output[0]);
            return nullptr;
        }
        return adoptRef(*new NativeMessagingHostHaiku(pid, input[1], output[0]));
    }

    ~NativeMessagingHostHaiku()
    {
        if (m_input >= 0)
            close(m_input);
    }

    // Starts reading; call once, on the main thread.
    void start(MessageHandler&& messageHandler, ExitHandler&& exitHandler)
    {
        ASSERT(isMainThread());
        m_messageHandler = WTF::move(messageHandler);
        m_exitHandler = WTF::move(exitHandler);
        Thread::create("Native messaging host"_s, [protectedThis = Ref { *this }] {
            protectedThis->read();
        })->detach();
    }

    void send(const String& messageJSON)
    {
        ASSERT(isMainThread());
        auto message = makeUTF8CString(messageJSON);
        if (m_input < 0 || message.length() > maximumMessageToHost)
            return;
        m_writer->dispatch([protectedThis = Ref { *this }, message = WTF::move(message)] {
            // A host that has gone must not end the browser.
            sigset_t pipeSignal;
            sigemptyset(&pipeSignal);
            sigaddset(&pipeSignal, SIGPIPE);
            pthread_sigmask(SIG_BLOCK, &pipeSignal, nullptr);
            Locker locker { protectedThis->m_inputLock };
            int fd = protectedThis->m_input;
            uint32_t length = message.length();
            if (fd < 0 || !writeAll(fd, std::as_bytes(std::span { &length, 1 })) || !writeAll(fd, std::as_bytes(message.span())))
                return;
        });
    }

    // Closes its input, which asks it to finish, and ends it if it does not.
    void terminate()
    {
        ASSERT(isMainThread());
        m_messageHandler = nullptr;
        m_exitHandler = nullptr;
        m_writer->dispatch([protectedThis = Ref { *this }] {
            Locker locker { protectedThis->m_inputLock };
            if (protectedThis->m_input >= 0) {
                close(protectedThis->m_input);
                protectedThis->m_input = -1;
            }
        });
        RunLoop::mainSingleton().dispatchAfter(2_s, [protectedThis = Ref { *this }] {
            if (!protectedThis->m_exited)
                kill(protectedThis->m_pid, SIGTERM);
        });
    }

private:
    NativeMessagingHostHaiku(pid_t pid, int input, int output)
        : m_pid(pid)
        , m_input(input)
        , m_output(output)
        , m_writer(WorkQueue::create("Native messaging host writer"_s))
    {
    }

    static bool writeAll(int fd, std::span<const std::byte> data)
    {
        while (!data.empty()) {
            ssize_t written = write(fd, data.data(), data.size());
            if (written < 0 && errno == EINTR)
                continue;
            if (written <= 0)
                return false;
            data = data.subspan(written);
        }
        return true;
    }

    static bool readAll(int fd, std::span<std::byte> data)
    {
        while (!data.empty()) {
            ssize_t got = ::read(fd, data.data(), data.size());
            if (got < 0 && errno == EINTR)
                continue;
            if (got <= 0)
                return false;
            data = data.subspan(got);
        }
        return true;
    }

    void read()
    {
        String error = "Native host has exited."_s;
        while (true) {
            uint32_t length = 0;
            if (!readAll(m_output, std::as_writable_bytes(std::span { &length, 1 })))
                break;
            if (length > maximumMessageFromHost) {
                error = "The native host sent a message over the 1 MB limit."_s;
                kill(m_pid, SIGTERM);
                break;
            }
            Vector<uint8_t> payload(length);
            if (!readAll(m_output, std::as_writable_bytes(payload.mutableSpan())))
                break;
            RunLoop::mainSingleton().dispatch([protectedThis = Ref { *this }, message = String::fromUTF8(payload.span()).isolatedCopy()]() mutable {
                if (protectedThis->m_messageHandler)
                    protectedThis->m_messageHandler(WTF::move(message));
            });
        }
        close(m_output);
        int status = 0;
        while (waitpid(m_pid, &status, 0) < 0 && errno == EINTR) { }
        RunLoop::mainSingleton().dispatch([protectedThis = Ref { *this }, error = error.isolatedCopy()]() mutable {
            protectedThis->m_exited = true;
            if (auto handler = std::exchange(protectedThis->m_exitHandler, nullptr))
                handler(WTF::move(error));
            protectedThis->m_messageHandler = nullptr;
        });
    }

    pid_t m_pid;
    Lock m_inputLock;
    int m_input WTF_GUARDED_BY_LOCK(m_inputLock);
    int m_output;
    const Ref<WorkQueue> m_writer;
    MessageHandler m_messageHandler;
    ExitHandler m_exitHandler;
    bool m_exited { false };
};

static std::optional<String> nativeMessagingRefusalHaiku(WebExtensionContext& context)
{
    if (!context.hasPermission(WebExtensionPermission::nativeMessaging()))
        return "The extension does not have the nativeMessaging permission."_s;
    return std::nullopt;
}

void WebExtensionContext::runtimeSendNativeMessage(const String& applicationID, const String& messageJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completionHandler)
{
    if (auto refusal = nativeMessagingRefusalHaiku(*this)) {
        completionHandler(makeUnexpected(*refusal));
        return;
    }
    auto launch = findNativeHostHaiku(*this, applicationID);
    RefPtr host = launch ? NativeMessagingHostHaiku::launch(*launch) : nullptr;
    if (!host) {
        completionHandler(makeUnexpected(nativeHostErrorText(applicationID)));
        return;
    }
    // One message and the first reply; then the host is asked to finish.
    auto completion = Box<CompletionHandler<void(std::expected<String, WebExtensionError>&&)>>::create(WTF::move(completionHandler));
    host->start([host = Ref { *host }, completion](String&& reply) {
        if (!*completion)
            return;
        if (!JSON::Value::parseJSON(reply))
            (*completion)(makeUnexpected(String { "The native host sent a message that is not valid JSON."_s }));
        else
            (*completion)(WTF::move(reply));
        host->terminate();
    }, [completion](String&& error) {
        if (*completion)
            (*completion)(makeUnexpected(WTF::move(error)));
    });
    host->send(messageJSON);
}

void WebExtensionContext::runtimeConnectNative(String&& applicationID, WebExtensionPortChannelIdentifier channelIdentifier, WebPageProxyIdentifier pageProxyIdentifier, CompletionHandler<void(std::expected<void, WebExtensionError>&&)>&& completionHandler)
{
    constexpr auto sourceContentWorldType = WebExtensionContentWorldType::Main;
    constexpr auto targetContentWorldType = WebExtensionContentWorldType::Native;

    // Add 1 for the starting port here so disconnect will balance with a decrement.
    addPorts(sourceContentWorldType, targetContentWorldType, channelIdentifier, { pageProxyIdentifier });

    // The port itself was created; a missing or refused host is reported through it.
    completionHandler({ });

    auto refusal = nativeMessagingRefusalHaiku(*this);
    auto launch = refusal ? std::nullopt : findNativeHostHaiku(*this, applicationID);
    RefPtr host = launch ? NativeMessagingHostHaiku::launch(*launch) : nullptr;
    if (!host) {
        // No native endpoint will join this channel. Tell the page's port now,
        // with the reason, and drop anything it already queued for the host.
        firePortDisconnectEventIfNeeded(targetContentWorldType, sourceContentWorldType, channelIdentifier, refusal.value_or(nativeHostErrorText(applicationID)));
        clearQueuedPortMessages(targetContentWorldType, channelIdentifier);
        return;
    }

    Ref nativePort = WebExtensionMessagePort::create(*this, String { applicationID }, channelIdentifier);
    // The extension's messages go to the host; its disconnect ends the host.
    nativePort->setMessageHandler(createSharedTask<void(const String&)>([host = Ref { *host }](const String& messageJSON) {
        host->send(messageJSON);
    }));
    nativePort->setDisconnectHandler(createSharedTask<void(WebExtensionMessagePort::Error)>([host = Ref { *host }](WebExtensionMessagePort::Error) {
        host->terminate();
    }));
    host->start([weakPort = WeakPtr { nativePort.get() }](String&& messageJSON) {
        if (RefPtr port = weakPort.get())
            port->sendMessage(messageJSON);
    }, [weakPort = WeakPtr { nativePort.get() }](String&& error) {
        if (RefPtr port = weakPort.get())
            port->disconnect({ { WebExtensionMessagePort::ErrorType::Unknown, WTF::move(error) } });
    });
    if (!addNativePort(nativePort)) {
        host->terminate();
        firePortDisconnectEventIfNeeded(targetContentWorldType, sourceContentWorldType, channelIdentifier, nativeHostErrorText(applicationID));
        clearQueuedPortMessages(targetContentWorldType, channelIdentifier);
        return;
    }
    sendQueuedNativePortMessagesIfNeeded(channelIdentifier);
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
