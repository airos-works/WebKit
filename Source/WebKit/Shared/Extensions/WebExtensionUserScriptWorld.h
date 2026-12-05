/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include <optional>
#include <wtf/text/MakeString.h>
#include <wtf/text/WTFString.h>

namespace WebKit {

// userScripts' USER_SCRIPT worlds (#381). The world's name carries what the
// web process needs: the extension, the worldId, and the world's
// configuration (messaging, and whether its csp allows eval). A changed
// configuration is a new world, which the user scripts move to.
// "WebExtensionUserScript-<extension>\n<m|->\n<e|->\n<worldId>"
static constexpr auto webExtensionUserScriptWorldPrefix = "WebExtensionUserScript-"_s;

struct WebExtensionUserScriptWorldName {
    String uniqueIdentifier;
    String worldIdentifier;
    bool messaging { false };
    bool evalAllowed { true };
};

inline String makeWebExtensionUserScriptWorldName(const WebExtensionUserScriptWorldName& name)
{
    return makeString(webExtensionUserScriptWorldPrefix, name.uniqueIdentifier, '\n', name.messaging ? 'm' : '-', '\n', name.evalAllowed ? 'e' : '-', '\n', name.worldIdentifier);
}

inline std::optional<WebExtensionUserScriptWorldName> parseWebExtensionUserScriptWorldName(const String& worldName)
{
    if (!worldName.startsWith(webExtensionUserScriptWorldPrefix))
        return std::nullopt;
    auto rest = worldName.substring(webExtensionUserScriptWorldPrefix.length());
    auto first = rest.find('\n');
    if (first == notFound || first + 5 > rest.length() || rest[first + 2] != '\n' || rest[first + 4] != '\n')
        return std::nullopt;
    WebExtensionUserScriptWorldName name;
    name.uniqueIdentifier = rest.left(first);
    name.messaging = rest[first + 1] == 'm';
    name.evalAllowed = rest[first + 3] == 'e';
    name.worldIdentifier = rest.substring(first + 5);
    return name;
}

// Whether a csp lets the world eval: no script-src (or default-src) limits
// it, or the one that applies has 'unsafe-eval'.
inline bool webExtensionUserScriptCSPAllowsEval(const String& csp)
{
    if (csp.isEmpty())
        return true;
    std::optional<bool> scriptSource;
    std::optional<bool> defaultSource;
    for (auto directive : StringView { csp }.split(';')) {
        auto trimmed = directive.trim([](char16_t character) { return character == ' ' || character == '\t'; });
        bool hasEval = trimmed.findIgnoringASCIICase("'unsafe-eval'"_s) != notFound;
        if (trimmed.startsWithIgnoringASCIICase("script-src "_s) || equalLettersIgnoringASCIICase(trimmed, "script-src"_s))
            scriptSource = hasEval;
        else if (trimmed.startsWithIgnoringASCIICase("default-src "_s) || equalLettersIgnoringASCIICase(trimmed, "default-src"_s))
            defaultSource = hasEval;
    }
    if (scriptSource)
        return *scriptSource;
    return defaultSource.value_or(true);
}

}
#endif
