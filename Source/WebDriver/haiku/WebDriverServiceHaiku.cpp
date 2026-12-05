/*
 * Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#include "config.h"
#include "WebDriverService.h"

#include "Capabilities.h"
#include "CapabilitiesSocket.h"
#include <wtf/JSONValues.h>

namespace WebDriver {

void WebDriverService::platformInit()
{
}

Capabilities WebDriverService::platformCapabilities()
{
    Capabilities capabilities;
    capabilities.platformName = String("haiku"_s);
    capabilities.setWindowRect = true;
    return capabilities;
}

bool WebDriverService::platformCompareBrowserVersions(const String&, const String&)
{
    return true;
}

// "summit:browserOptions": {"binary": path, "args": [strings]}, as
// webkitgtk:browserOptions. Without it the driver starts the installed
// Summit (SUMMIT_WEBDRIVER_BROWSER names another).
bool WebDriverService::platformValidateCapability(const String& name, const Ref<JSON::Value>& value) const
{
    if (name != "summit:browserOptions"_s)
        return true;

    auto browserOptions = value->asObject();
    if (!browserOptions)
        return false;

    if (browserOptions->isNull())
        return true;

    if (auto binaryValue = browserOptions->getValue("binary"_s)) {
        if (!binaryValue->asString())
            return false;
    }

    if (auto browserArgumentsValue = browserOptions->getValue("args"_s)) {
        auto browserArguments = browserArgumentsValue->asArray();
        if (!browserArguments)
            return false;

        unsigned browserArgumentsLength = browserArguments->length();
        for (unsigned i = 0; i < browserArgumentsLength; ++i) {
            if (!browserArguments->get(i)->asString())
                return false;
        }
    }

    return true;
}

bool WebDriverService::platformMatchCapability(const String&, const Ref<JSON::Value>&) const
{
    return true;
}

void WebDriverService::platformParseCapabilities(const JSON::Object& matchedCapabilities, Capabilities& capabilities) const
{
    CapabilitiesSocket::parseCapabilities(matchedCapabilities, capabilities);

    auto browserOptions = matchedCapabilities.getObject("summit:browserOptions"_s);
    if (!browserOptions)
        return;

    auto binary = browserOptions->getString("binary"_s);
    if (!binary.isNull())
        capabilities.browserBinary = binary;

    if (auto browserArguments = browserOptions->getArray("args"_s)) {
        unsigned browserArgumentsLength = browserArguments->length();
        Vector<String> arguments;
        arguments.reserveInitialCapacity(browserArgumentsLength);
        for (unsigned i = 0; i < browserArgumentsLength; ++i) {
            auto argument = browserArguments->get(i)->asString();
            if (!argument.isNull())
                arguments.append(WTF::move(argument));
        }
        capabilities.browserArguments = WTF::move(arguments);
    }
}

bool WebDriverService::platformSupportProxyType(const String&) const
{
    return false;
}

bool WebDriverService::platformSupportBidi() const
{
    return false;
}

} // namespace WebDriver
