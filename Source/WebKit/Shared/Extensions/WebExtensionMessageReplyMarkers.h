/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include <wtf/text/ASCIILiteral.h>
#include <wtf/text/WTFString.h>

namespace WebKit {

// A web process's answer to a runtime message is JSON text, or null when no
// listener answered. JSON never starts with a control character, so these
// mark the other answers (#369):
// - a listener got the message and none answered: the sender's promise
//   resolves undefined, where with no listener at all it rejects with
//   "Could not establish connection. Receiving end does not exist.";
// - a listener's promise rejected: the sender's promise rejects with the
//   error's message, which follows the marker.
static constexpr auto webExtensionListenedWithoutReplyMarker = "\x01L"_s;
static constexpr auto webExtensionReplyErrorMarker = "\x01E"_s;
static constexpr auto webExtensionNoReceiverError = "Could not establish connection. Receiving end does not exist."_s;

inline bool isWebExtensionReplyError(const String& reply) { return reply.startsWith(webExtensionReplyErrorMarker); }
inline String webExtensionReplyErrorMessage(const String& reply) { return reply.substring(webExtensionReplyErrorMarker.length()); }
inline bool isWebExtensionListenedWithoutReply(const String& reply) { return reply == webExtensionListenedWithoutReplyMarker; }

}
#endif
