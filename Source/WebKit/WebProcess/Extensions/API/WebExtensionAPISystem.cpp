/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPISystem.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "WebExtensionAPINamespacesHaiku.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include <wtf/text/MakeString.h>

namespace WebKit {

// The answers come from the browser (the NAMESPACE browser command,
// namespace "system", method "cpu.getInfo", "storage.getInfo", ...).

bool WebExtensionAPISystem::isPropertyAllowed(const ASCIILiteral& name, WebPage*)
{
    return extensionContext().hasPermission(makeString("system."_s, name));
}

WebExtensionAPISystemInfoHaiku& WebExtensionAPISystem::cpu()
{
    if (!m_cpu)
        m_cpu = WebExtensionAPISystemInfoHaiku::create(*this, "cpu"_s);
    return *m_cpu;
}

WebExtensionAPISystemInfoHaiku& WebExtensionAPISystem::memory()
{
    if (!m_memory)
        m_memory = WebExtensionAPISystemInfoHaiku::create(*this, "memory"_s);
    return *m_memory;
}

WebExtensionAPISystemStorage& WebExtensionAPISystem::storage()
{
    if (!m_storage)
        m_storage = WebExtensionAPISystemStorage::create(*this);
    return *m_storage;
}

WebExtensionAPISystemDisplay& WebExtensionAPISystem::display()
{
    if (!m_display)
        m_display = WebExtensionAPISystemDisplay::create(*this);
    return *m_display;
}

static void send(WebExtensionAPIObject& object, ASCIILiteral method, Ref<JSON::Object>&& arguments, Ref<WebExtensionCallbackHandler>&& callback)
{
    sendExtensionNamespaceMessageHaiku(object.extensionContext().identifier(), makeString("system."_s, method), WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPISystemInfoHaiku::getInfo(Ref<WebExtensionCallbackHandler>&& callback)
{
    send(*this, m_name == "cpu"_s ? "cpu.getInfo"_s : "memory.getInfo"_s, JSON::Object::create(), WTF::move(callback));
}

void WebExtensionAPISystemStorage::getInfo(Ref<WebExtensionCallbackHandler>&& callback)
{
    send(*this, "storage.getInfo"_s, JSON::Object::create(), WTF::move(callback));
}

void WebExtensionAPISystemStorage::ejectDevice(const String& id, Ref<WebExtensionCallbackHandler>&& callback)
{
    Ref arguments = JSON::Object::create();
    arguments->setString("id"_s, id);
    send(*this, "storage.ejectDevice"_s, WTF::move(arguments), WTF::move(callback));
}

void WebExtensionAPISystemStorage::getAvailableCapacity(const String& id, Ref<WebExtensionCallbackHandler>&& callback)
{
    Ref arguments = JSON::Object::create();
    arguments->setString("id"_s, id);
    send(*this, "storage.getAvailableCapacity"_s, WTF::move(arguments), WTF::move(callback));
}

RefPtr<JSON::Object> WebExtensionAPISystemStorage::storageUnitTypes()
{
    Ref object = JSON::Object::create();
    object->setString("FIXED"_s, "fixed"_s);
    object->setString("REMOVABLE"_s, "removable"_s);
    object->setString("UNKNOWN"_s, "unknown"_s);
    return object;
}

RefPtr<JSON::Object> WebExtensionAPISystemStorage::ejectDeviceResultCodes()
{
    Ref object = JSON::Object::create();
    for (auto code : { "success"_s, "in_use"_s, "no_such_device"_s, "failure"_s })
        object->setString(String(code).convertToASCIIUppercase(), code);
    return object;
}

WebExtensionAPIEvent& WebExtensionAPISystemStorage::onAttached()
{
    if (!m_onAttached)
        m_onAttached = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::SystemStorageOnAttachedHaiku);
    return *m_onAttached;
}

WebExtensionAPIEvent& WebExtensionAPISystemStorage::onDetached()
{
    if (!m_onDetached)
        m_onDetached = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::SystemStorageOnDetachedHaiku);
    return *m_onDetached;
}

void WebExtensionAPISystemDisplay::getInfo(RefPtr<JSON::Value> flags, Ref<WebExtensionCallbackHandler>&& callback)
{
    RefPtr object = flags ? flags->asObject() : nullptr;
    send(*this, "display.getInfo"_s, object ? object.releaseNonNull() : JSON::Object::create(), WTF::move(callback));
}

void WebExtensionAPISystemDisplay::getDisplayLayout(Ref<WebExtensionCallbackHandler>&& callback)
{
    send(*this, "display.getDisplayLayout"_s, JSON::Object::create(), WTF::move(callback));
}

// Chrome's answer on its desktop platforms (system_display_api.cc).
static constexpr auto chromeOSOnly = "Function available only on ChromeOS."_s;

void WebExtensionAPISystemDisplay::setDisplayProperties(const String&, RefPtr<JSON::Value>, Ref<WebExtensionCallbackHandler>&& callback)
{
    callback->reportError(chromeOSOnly);
}

void WebExtensionAPISystemDisplay::setDisplayLayout(JSValueRef, Ref<WebExtensionCallbackHandler>&& callback)
{
    callback->reportError(chromeOSOnly);
}

void WebExtensionAPISystemDisplay::showNativeTouchCalibration(const String&, Ref<WebExtensionCallbackHandler>&& callback)
{
    callback->reportError(chromeOSOnly);
}

void WebExtensionAPISystemDisplay::setMirrorMode(RefPtr<JSON::Value>, Ref<WebExtensionCallbackHandler>&& callback)
{
    callback->reportError(chromeOSOnly);
}

RefPtr<JSON::Object> WebExtensionAPISystemDisplay::layoutPositions()
{
    Ref object = JSON::Object::create();
    for (auto position : { "top"_s, "right"_s, "bottom"_s, "left"_s })
        object->setString(String(position).convertToASCIIUppercase(), position);
    return object;
}

RefPtr<JSON::Object> WebExtensionAPISystemDisplay::mirrorModes()
{
    Ref object = JSON::Object::create();
    object->setString("OFF"_s, "off"_s);
    object->setString("NORMAL"_s, "normal"_s);
    object->setString("MIXED"_s, "mixed"_s);
    return object;
}

RefPtr<JSON::Object> WebExtensionAPISystemDisplay::activeStates()
{
    Ref object = JSON::Object::create();
    object->setString("ACTIVE"_s, "active"_s);
    object->setString("INACTIVE"_s, "inactive"_s);
    return object;
}

WebExtensionAPIEvent& WebExtensionAPISystemDisplay::onDisplayChanged()
{
    if (!m_onDisplayChanged)
        m_onDisplayChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::SystemDisplayOnDisplayChangedHaiku);
    return *m_onDisplayChanged;
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
