/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionManagementHaiku.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "WebExtensionContext.h"
#include "WebExtensionContextProxyMessages.h"
#include "WebExtensionController.h"
#include "WebExtensionEventListenerType.h"
#include "WebExtensionUtilities.h"
#include "WebKitContext.h"
#include <wtf/JSONValues.h>
#include <wtf/text/MakeString.h>

namespace WebKit {

void webExtensionManagementQueryHaiku(WebExtensionContext& context, const String& requestedMethod, const String& argumentsJSON, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    // "management.METHOD" or "runtime.METHOD".
    bool runtime = requestedMethod.startsWith("runtime."_s);
    auto method = requestedMethod.substring(requestedMethod.find('.') + 1);
    auto apiName = makeString(runtime ? "runtime."_s : "management."_s, method, "()"_s);

    // What any extension may ask about itself (Chrome and Firefox need no
    // permission for these), and what needs the management permission.
    static constexpr std::array ownMethods { "getSelf"_s, "uninstallSelf"_s, "getPermissionWarningsByManifest"_s };
    static constexpr std::array managementMethods { "getAll"_s, "get"_s, "setEnabled"_s, "uninstall"_s, "getPermissionWarningsById"_s };
    static constexpr std::array runtimeMethods { "setUninstallURL"_s, "requestUpdateCheck"_s };
    bool known = runtime ? std::ranges::find(runtimeMethods, method) != runtimeMethods.end()
        : std::ranges::find(ownMethods, method) != ownMethods.end() || std::ranges::find(managementMethods, method) != managementMethods.end();
    if (!known) {
        completion(toWebExtensionError(apiName, nullString(), "it is not implemented"_s));
        return;
    }
    if (!runtime && std::ranges::find(managementMethods, method) != managementMethods.end() && !context.hasPermission("management"_s)) {
        completion(toWebExtensionError(apiName, nullString(), "the extension has no management permission"_s));
        return;
    }
    RefPtr value = JSON::Value::parseJSON(argumentsJSON);
    RefPtr arguments = value ? value->asObject() : nullptr;
    if (!arguments) {
        completion(toWebExtensionError(apiName, nullString(), "invalid arguments"_s));
        return;
    }
    if (method == "setUninstallURL"_s) {
        // Chrome's checks: http or https, at most 1023 characters; empty clears it.
        auto url = arguments->getString("url"_s);
        if (!url.isEmpty()) {
            URL parsed { url };
            if (!parsed.isValid() || !parsed.protocolIsInHTTPFamily()) {
                completion(toWebExtensionError(apiName, "url"_s, "Invalid URL: it must be an http or https address"_s));
                return;
            }
            if (url.length() > 1023) {
                completion(toWebExtensionError(apiName, "url"_s, "URL is too long"_s));
                return;
            }
        }
    }

    BMessage message(B_WEBKIT_BROWSER_COMMAND);
    if (message.AddUInt32("command", B_WEBKIT_BROWSER_MANAGEMENT) != B_OK || message.AddString("method", makeUTF8CString(method).legacyCStringPointer()) != B_OK
        || message.AddString("arguments", makeUTF8CString(arguments->toJSONString()).legacyCStringPointer()) != B_OK) {
        completion(toWebExtensionError(apiName, nullString(), "out of memory"_s));
        return;
    }
    context.sendNativeBrowserQueryHaiku(WTF::move(message), apiName, WTF::move(completion));
}

void webExtensionsChangedHaiku(WebExtensionController& controller, const String& event, const String& extension, const String& json)
{
    if (event == "update_available"_s) {
        for (Ref context : controller.extensionContexts()) {
            if (!context->isLoaded() || context->uniqueIdentifier() != extension)
                continue;
            context->wakeUpBackgroundContentIfNecessaryToFireEvents({ WebExtensionEventListenerType::RuntimeOnUpdateAvailable }, [context, json] {
                // runtime events travel as the history events do (WebExtensionAPIHistory.cpp).
                constexpr auto type = WebExtensionEventListenerType::RuntimeOnUpdateAvailable;
                context->sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchHistoryEventHaiku(type, json));
            });
        }
        return;
    }
    std::optional<WebExtensionEventListenerType> type;
    if (event == "installed"_s)
        type = WebExtensionEventListenerType::ManagementOnInstalled;
    else if (event == "uninstalled"_s)
        type = WebExtensionEventListenerType::ManagementOnUninstalled;
    else if (event == "enabled"_s)
        type = WebExtensionEventListenerType::ManagementOnEnabled;
    else if (event == "disabled"_s)
        type = WebExtensionEventListenerType::ManagementOnDisabled;
    if (!type)
        return;
    for (Ref context : controller.extensionContexts()) {
        if (!context->isLoaded() || context->uniqueIdentifier() == extension || !context->hasPermission("management"_s))
            continue;
        context->wakeUpBackgroundContentIfNecessaryToFireEvents({ *type }, [context, type = *type, json] {
            context->sendToProcessesForEvent(type, Messages::WebExtensionContextProxy::DispatchHistoryEventHaiku(type, json));
        });
    }
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
