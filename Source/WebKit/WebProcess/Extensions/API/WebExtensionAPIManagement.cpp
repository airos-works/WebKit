/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIManagement.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "MessageSenderInlines.h"
#include "WebExtensionContextMessages.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionLocalization.h"
#include "WebExtensionUtilities.h"
#include "WebProcess.h"
#include <wtf/JSONValues.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringToIntegerConversion.h>

namespace WebKit {
// Documentation: https://developer.mozilla.org/docs/Mozilla/Add-ons/WebExtensions/API/management
// The browser answers (the MANAGEMENT browser command): it knows every
// installed extension, enabled or not. With the management permission an
// extension sees and manages the others; any extension sees and removes itself.
static JSValueRef toJSValue(WebExtensionCallbackHandler& callback, const JSON::Value& value)
{
    return JSValueMakeFromJSONString(callback.globalContext(), toJSString(value.toJSONString()).get());
}
Ref<JSON::Object> WebExtensionAPIManagement::selfInfo()
{
    Ref context = extensionContext();
    RefPtr manifest = context->manifest();
    RefPtr localization = context->localization();
    auto text = [&](ASCIILiteral key) {
        auto value = manifest ? manifest->getString(key) : String();
        return localization && !value.isEmpty() ? localization->localizedStringForString(value) : value;
    };
    Ref info = JSON::Object::create();
    info->setString("id"_s, context->uniqueIdentifier());
    info->setString("name"_s, text("name"_s));
    info->setString("shortName"_s, text("short_name"_s).isEmpty() ? text("name"_s) : text("short_name"_s));
    info->setString("description"_s, text("description"_s));
    info->setString("version"_s, text("version"_s));
    if (auto versionName = text("version_name"_s); !versionName.isEmpty())
        info->setString("versionName"_s, versionName);
    info->setBoolean("enabled"_s, true);
    info->setBoolean("mayDisable"_s, true);
    info->setBoolean("mayEnable"_s, true);
    info->setString("type"_s, "extension"_s);
    info->setString("installType"_s, "normal"_s);
    if (auto homepage = text("homepage_url"_s); !homepage.isEmpty())
        info->setString("homepageUrl"_s, homepage);
    auto optionsPage = manifest ? manifest->getString("options_page"_s) : String();
    if (optionsPage.isEmpty() && manifest) {
        if (RefPtr optionsUI = manifest->getObject("options_ui"_s))
            optionsPage = optionsUI->getString("page"_s);
    }
    info->setString("optionsUrl"_s, optionsPage.isEmpty() ? emptyString() : URL { context->baseURL(), optionsPage }.string());
    Ref icons = JSON::Array::create();
    if (RefPtr manifestIcons = manifest ? manifest->getObject("icons"_s) : nullptr) {
        for (auto& key : manifestIcons->keys()) {
            auto size = parseInteger<unsigned>(key);
            auto path = manifestIcons->getString(key);
            if (!size || path.isEmpty())
                continue;
            Ref icon = JSON::Object::create();
            icon->setInteger("size"_s, *size);
            icon->setString("url"_s, URL { context->baseURL(), path }.string());
            icons->pushObject(WTF::move(icon));
        }
    }
    info->setArray("icons"_s, WTF::move(icons));
    Ref permissions = JSON::Array::create();
    Ref hostPermissions = JSON::Array::create();
    for (auto key : { "permissions"_s, "host_permissions"_s }) {
        RefPtr values = manifest ? manifest->getArray(key) : nullptr;
        if (!values)
            continue;
        for (Ref value : *values) {
            auto name = value->asString();
            if (name.isEmpty())
                continue;
            if (name.contains(':') || name == "<all_urls>"_s)
                hostPermissions->pushString(name);
            else
                permissions->pushString(name);
        }
    }
    info->setArray("permissions"_s, WTF::move(permissions));
    info->setArray("hostPermissions"_s, WTF::move(hostPermissions));
    return info;
}
bool WebExtensionAPIManagement::isPropertyAllowed(const ASCIILiteral&, WebPage*)
{
    return extensionContext().hasPermission("management"_s);
}

void WebExtensionAPIManagement::sendManagementQuery(ASCIILiteral method, Ref<JSON::Object>&& arguments, CompletionHandler<void(std::expected<String, WebExtensionError>&&)>&& completion)
{
    WebProcess::singleton().sendWithAsyncReply(Messages::WebExtensionContext::SidebarActionHaiku(makeString("management."_s, method), arguments->toJSONString()),
        WTF::move(completion), extensionContext().identifier());
}

static void callWithJSON(WebExtensionCallbackHandler& callback, const String& json)
{
    auto context = callback.globalContext();
    callback.call(json.isEmpty() ? JSValueMakeNull(context) : JSValueMakeFromJSONString(context, toJSString(json).get()));
}

void WebExtensionAPIManagement::getSelf(Ref<WebExtensionCallbackHandler>&& callback)
{
    // The browser knows how the extension was installed and whether it may
    // be disabled; without its answer (a port that has no MANAGEMENT
    // command), the manifest's details do.
    sendManagementQuery("getSelf"_s, JSON::Object::create(), [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
        RefPtr value = result ? JSON::Value::parseJSON(*result) : nullptr;
        RefPtr info = value ? value->asObject() : nullptr;
        if (info) {
            callback->call(toJSValue(callback, *info));
            return;
        }
        callback->call(toJSValue(callback, protectedThis->selfInfo()));
    });
}

void WebExtensionAPIManagement::getAll(Ref<WebExtensionCallbackHandler>&& callback)
{
    sendManagementQuery("getAll"_s, JSON::Object::create(), [protectedThis = Ref { *this }, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
        RefPtr value = result ? JSON::Value::parseJSON(*result) : nullptr;
        if (value && value->asArray()) {
            callback->call(toJSValue(callback, *value));
            return;
        }
        // Without the browser's list, this extension is the one known.
        Ref list = JSON::Array::create();
        list->pushObject(protectedThis->selfInfo());
        callback->call(toJSValue(callback, list));
    });
}

void WebExtensionAPIManagement::get(const String& identifier, Ref<WebExtensionCallbackHandler>&& callback)
{
    Ref arguments = JSON::Object::create();
    arguments->setString("id"_s, identifier);
    sendManagementQuery("get"_s, WTF::move(arguments), [protectedThis = Ref { *this }, identifier, callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
        if (result) {
            callWithJSON(callback, *result);
            return;
        }
        if (identifier == protectedThis->extensionContext().uniqueIdentifier()) {
            callback->call(toJSValue(callback, protectedThis->selfInfo()));
            return;
        }
        callback->reportError(result.error());
    });
}

void WebExtensionAPIManagement::setEnabled(const String& identifier, bool enabled, Ref<WebExtensionCallbackHandler>&& callback)
{
    Ref arguments = JSON::Object::create();
    arguments->setString("id"_s, identifier);
    arguments->setBoolean("enabled"_s, enabled);
    sendManagementQuery("setEnabled"_s, WTF::move(arguments), [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
        if (!result) {
            callback->reportError(result.error());
            return;
        }
        callback->call();
    });
}

static Ref<JSON::Object> uninstallArguments(RefPtr<JSON::Value> options)
{
    RefPtr object = options ? options->asObject() : nullptr;
    Ref arguments = JSON::Object::create();
    arguments->setBoolean("showConfirmDialog"_s, object && object->getBoolean("showConfirmDialog"_s).value_or(false));
    return arguments;
}

void WebExtensionAPIManagement::uninstall(const String& identifier, RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback)
{
    // Another extension's removal is always confirmed by the user (Chrome's rule).
    Ref arguments = uninstallArguments(options);
    arguments->setString("id"_s, identifier);
    sendManagementQuery("uninstall"_s, WTF::move(arguments), [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
        if (!result) {
            callback->reportError(result.error());
            return;
        }
        callback->call();
    });
}

void WebExtensionAPIManagement::uninstallSelf(RefPtr<JSON::Value> options, Ref<WebExtensionCallbackHandler>&& callback)
{
    // The extension goes away with its pages: an answer comes only when the
    // user says no (or the browser cannot remove it).
    sendManagementQuery("uninstallSelf"_s, uninstallArguments(options), [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
        if (!result) {
            callback->reportError(result.error());
            return;
        }
        callback->call();
    });
}

void WebExtensionAPIManagement::getPermissionWarningsById(const String& identifier, Ref<WebExtensionCallbackHandler>&& callback)
{
    Ref arguments = JSON::Object::create();
    arguments->setString("id"_s, identifier);
    sendManagementQuery("getPermissionWarningsById"_s, WTF::move(arguments), [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
        if (!result) {
            callback->reportError(result.error());
            return;
        }
        callWithJSON(callback, *result);
    });
}

void WebExtensionAPIManagement::getPermissionWarningsByManifest(const String& manifest, Ref<WebExtensionCallbackHandler>&& callback)
{
    RefPtr parsed = JSON::Value::parseJSON(manifest);
    if (!parsed || !parsed->asObject()) {
        callback->reportError("Manifest is not valid JSON."_s);
        return;
    }
    Ref arguments = JSON::Object::create();
    arguments->setString("manifest"_s, manifest);
    sendManagementQuery("getPermissionWarningsByManifest"_s, WTF::move(arguments), [callback = WTF::move(callback)](std::expected<String, WebExtensionError>&& result) {
        if (!result) {
            callback->reportError(result.error());
            return;
        }
        callWithJSON(callback, *result);
    });
}

void WebExtensionAPIManagement::install(RefPtr<JSON::Value>, Ref<WebExtensionCallbackHandler>&& callback)
{
    // Firefox installs themes from Firefox Add-ons with it; Summit has no themes.
    callback->reportError("Summit cannot install themes."_s);
}

WebExtensionAPIEvent& WebExtensionAPIManagement::onDisabled()
{
    if (!m_onDisabled)
        m_onDisabled = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::ManagementOnDisabled);
    return *m_onDisabled;
}
WebExtensionAPIEvent& WebExtensionAPIManagement::onEnabled()
{
    if (!m_onEnabled)
        m_onEnabled = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::ManagementOnEnabled);
    return *m_onEnabled;
}
WebExtensionAPIEvent& WebExtensionAPIManagement::onInstalled()
{
    if (!m_onInstalled)
        m_onInstalled = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::ManagementOnInstalled);
    return *m_onInstalled;
}
WebExtensionAPIEvent& WebExtensionAPIManagement::onUninstalled()
{
    if (!m_onUninstalled)
        m_onUninstalled = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::ManagementOnUninstalled);
    return *m_onUninstalled;
}
}
#endif
