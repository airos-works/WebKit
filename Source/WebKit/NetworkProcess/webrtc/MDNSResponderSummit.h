/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#if ENABLE(WEB_RTC) && USE(SUMMIT) && OS(ANDROID)

#include <netinet/in.h>
#include <optional>
#include <wtf/CompletionHandler.h>
#include <wtf/Forward.h>

// The mDNS names of WebRTC host candidates on Android. GTK and WPE register
// them with Avahi over D-Bus, Cocoa with Bonjour and air/OS with mdns_server
// (Shared/haiku/MDNSResponderHaiku.h); an Android app has none of these, so
// the network process answers for its names itself, as Chrome's network
// service does: a multicast DNS responder (RFC 6762) for the A records of the
// names it was given, and a resolver for the names of other peers, which
// Android's resolver does not ask for on every version.
//
// It runs on the main run loop, and only while it has names or questions:
// the socket is closed and Wi-Fi multicast reception (a battery cost on
// Android, which filters multicast by default) is released when it has none.
namespace WebKit::MDNSResponderSummit {

// Answers for name (a "<UUID>.local" name) with address until it is
// unregistered. False when the responder cannot run.
bool registerName(const String& name, const in_addr& address);
void unregisterName(const String& name);

// The address of a name registered in this process.
std::optional<in_addr> registeredAddress(const String& name);

// Resolves a ".local" name with mDNS questions; nullopt when nothing answers
// within a few seconds.
void resolve(const String& name, CompletionHandler<void(std::optional<in_addr>)>&&);

} // namespace WebKit::MDNSResponderSummit

#endif
