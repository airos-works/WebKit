/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIPublicSuffix.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "JSWebExtensionWrapper.h"
#include "WebExtensionUtilities.h"
#include <WebCore/PublicSuffixStore.h>
#include <wtf/URL.h>
#include <wtf/URLHelpers.h>
#include <wtf/text/MakeString.h>

namespace WebKit {

// The host name as the list knows it: lower case, punycode, no final dot.
// Null when it is not a host name.
static String canonicalHost(const String& hostname)
{
    if (hostname.isEmpty() || hostname.contains('/') || hostname.contains(':') || hostname.contains('@') || hostname.contains('?') || hostname.contains('#'))
        return { };
    URL url { makeString("http://"_s, hostname, '/') };
    if (!url.isValid())
        return { };
    auto host = url.host().toString();
    if (host.endsWith('.'))
        host = host.left(host.length() - 1);
    return host;
}

static String knownSuffix(const String& host)
{
    auto& store = WebCore::PublicSuffixStore::singleton();
    // The longest suffix of host that is in the list.
    StringView remaining = host;
    while (!remaining.isEmpty()) {
        if (store.isPublicSuffix(remaining))
            return remaining.toString();
        size_t dot = remaining.find('.');
        if (dot == notFound)
            break;
        remaining = remaining.substring(dot + 1);
    }
    return { };
}

static JSValueRef stringOrUndefined(JSContextRef context, const String& value)
{
    return value.isEmpty() ? JSValueMakeUndefined(context) : toJSValueRef(context, value);
}

bool WebExtensionAPIPublicSuffix::isKnownSuffix(const String& hostname, String&)
{
    auto host = canonicalHost(hostname);
    return !host.isEmpty() && !URL::hostIsIPAddress(host) && WebCore::PublicSuffixStore::singleton().isPublicSuffix(host);
}

JSValueRef WebExtensionAPIPublicSuffix::getKnownSuffix(JSContextRef context, const String& hostname, String&)
{
    auto host = canonicalHost(hostname);
    if (host.isEmpty() || URL::hostIsIPAddress(host))
        return JSValueMakeUndefined(context);
    return stringOrUndefined(context, knownSuffix(host));
}

JSValueRef WebExtensionAPIPublicSuffix::getDomain(JSContextRef context, const String& hostname, RefPtr<JSON::Value> options, String& exception)
{
    RefPtr<JSON::Object> object;
    if (options && options->type() != JSON::Value::Type::Null) {
        object = options->asObject();
        if (!object) {
            exception = toErrorString(nullString(), "options"_s, "an object is expected"_s);
            return JSValueMakeUndefined(context);
        }
    }
    auto flag = [&](ASCIILiteral name) {
        return object && object->getBoolean(name).value_or(false);
    };
    auto encoding = object ? object->getString("encoding"_s) : String();
    if (!encoding.isNull() && encoding != "punycode"_s && encoding != "display"_s) {
        exception = toErrorString(nullString(), "encoding"_s, "it must be 'punycode' or 'display'"_s);
        return JSValueMakeUndefined(context);
    }
    auto host = canonicalHost(hostname);
    if (host.isEmpty())
        return JSValueMakeUndefined(context);
    if (URL::hostIsIPAddress(host))
        return flag("allowIPAddress"_s) ? toJSValueRef(context, host) : JSValueMakeUndefined(context);

    String domain;
    auto suffix = knownSuffix(host);
    if (suffix == host)
        domain = flag("allowPlainSuffix"_s) ? host : String();
    else if (!suffix.isEmpty()) {
        // One label more than the suffix.
        auto rest = host.left(host.length() - suffix.length() - 1);
        size_t dot = rest.reverseFind('.');
        domain = dot == notFound ? host : host.substring(dot + 1);
    } else if (flag("allowUnknownSuffix"_s)) {
        // Unknown top-level names count as suffixes: their last label is one.
        size_t last = host.reverseFind('.');
        if (last == notFound)
            domain = flag("allowPlainSuffix"_s) ? host : String();
        else {
            size_t previous = last ? host.reverseFind('.', last - 1) : notFound;
            domain = previous == notFound ? host : host.substring(previous + 1);
        }
    }
    if (domain.isEmpty())
        return JSValueMakeUndefined(context);
    if (encoding == "display"_s && domain.containsIgnoringASCIICase("xn--"_s)) {
        // The browser's address field form, which keeps punycode for
        // confusable names.
        auto visible = WTF::URLHelpers::userVisibleURL(makeUTF8CString(makeString("http://"_s, domain, '/')).span());
        if (visible.startsWith("http://"_s) && visible.endsWith('/'))
            domain = visible.substring(7, visible.length() - 8);
    }
    return toJSValueRef(context, domain);
}

RefPtr<JSON::Object> WebExtensionAPIPublicSuffix::domainEncodings()
{
    Ref object = JSON::Object::create();
    object->setString("PUNYCODE"_s, "punycode"_s);
    object->setString("DISPLAY"_s, "display"_s);
    return object;
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
