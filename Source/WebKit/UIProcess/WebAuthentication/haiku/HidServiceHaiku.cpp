/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */

#include "config.h"
#include "HidService.h"

#if ENABLE(WEB_AUTHN) && PLATFORM(HAIKU)

#include "HIDDeviceHaiku.h"
#include "fido/CtapHidDriver.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <wtf/NeverDestroyed.h>
#include <wtf/RunLoop.h>
#include <wtf/WorkQueue.h>

namespace WebKit {
using namespace fido;

namespace {

WorkQueue& securityKeyQueueHaiku()
{
    static NeverDestroyed<Ref<WorkQueue>> queue = WorkQueue::create("Summit security keys"_s);
    return queue.get();
}

// How often the USB devices are looked at while a request waits for a key.
// Listing /dev/bus/usb is cheap; a device's descriptors are read once.
constexpr Seconds lookInterval = 1_s;

// SUMMIT_SECURITY_KEY_TRACE=1: every HID interface looked at is logged once
// per request, with its top-level collections, to check what the browser
// sees without a key.
bool traceHaiku()
{
    static const bool trace = [] {
        const char* value = std::getenv("SUMMIT_SECURITY_KEY_TRACE");
        return value && std::strcmp(value, "0");
    }();
    return trace;
}

std::string keyNameHaiku(const HIDHaiku::Interface& interface)
{
    return interface.path + '#' + std::to_string(interface.number) + '#' + interface.identity;
}

std::string collectionsHaiku(const HIDHaiku::Interface& interface)
{
    std::string result;
    for (auto& collection : interface.descriptor.collections) {
        char text[32];
        std::snprintf(text, sizeof(text), "%s%04x:%04x", result.empty() ? "" : " ", collection.usagePage, collection.usage);
        result += text;
    }
    return result;
}

struct OpenedKeyHaiku {
    std::string name;
    std::string product;
    uint16_t vendorId { 0 };
    uint16_t productId { 0 };
    std::shared_ptr<HIDHaiku::Connection> connection;
    uint64_t identifier { 0 };
    HIDHaiku::Error error { HIDHaiku::Error::None };
};

} // namespace

Ref<HidService> HidService::create(AuthenticatorTransportServiceObserver& observer)
{
    return adoptRef(*new HidService(observer));
}

HidService::HidService(AuthenticatorTransportServiceObserver& observer)
    : FidoService(observer)
{
}

HidService::~HidService() = default;

void HidService::startDiscoveryInternal()
{
    platformStartDiscovery();
}

void HidService::platformStartDiscovery()
{
    lookForKeys();
}

Ref<HidConnection> HidService::createHidConnection(IOHIDDeviceRef) const
{
    // Real keys come with their open interface (lookForKeys); only the
    // mocks add a device by handle, and they make their own connection.
    RELEASE_ASSERT_NOT_REACHED();
}

void HidService::deviceAdded(IOHIDDeviceRef device)
{
    getInfo(CtapHidDriver::create(createHidConnection(device)));
}

// Looks at the USB devices on the security key queue, opens the keys not
// handed on yet there (opening raw USB blocks), and hands them to FidoService
// on the main thread. Then again in a second, while the service is there:
// the request that owns it ends it.
void HidService::lookForKeys()
{
    if (m_looking)
        return;
    m_looking = true;
    securityKeyQueueHaiku().dispatch([weakThis = WeakPtr { *this }, known = m_keys, trace = traceHaiku() && m_lastCensus.empty()]() mutable {
        size_t devices = 0;
        std::vector<HIDHaiku::Interface> interfaces;
        auto keys = HIDHaiku::enumerateSecurityKeys(&devices, &interfaces);
        if (trace) {
            for (auto& interface : interfaces) {
                std::fprintf(stderr, "Summit security keys: HID interface %04x:%04x #%u \"%s\", collections %s%s\n", interface.vendorId, interface.productId,
                    interface.number, interface.product.c_str(), collectionsHaiku(interface).c_str(), HIDHaiku::securityKey(interface.descriptor) ? " (FIDO)" : "");
            }
        }
        std::set<std::string> present;
        std::vector<OpenedKeyHaiku> opened;
        for (auto& key : keys) {
            auto name = keyNameHaiku(key);
            present.insert(name);
            if (known.contains(name))
                continue;
            OpenedKeyHaiku result;
            result.name = WTF::move(name);
            result.product = key.product;
            result.vendorId = key.vendorId;
            result.productId = key.productId;
            result.identifier = HidConnection::nextIdentifier();
            result.connection = HIDHaiku::Connection::open(key, [identifier = result.identifier](uint8_t, std::vector<uint8_t>&& report, bool gone) {
                HidConnection::deliverInput(identifier, Vector<uint8_t>(std::span<const uint8_t>(report.data(), report.size())), gone);
            }, result.error, true);
            opened.push_back(WTF::move(result));
        }
        RunLoop::mainSingleton().dispatch([weakThis = WTF::move(weakThis), devices, hidInterfaces = interfaces.size(), keyCount = keys.size(), present = WTF::move(present), opened = WTF::move(opened)]() mutable {
            RefPtr protectedThis = weakThis.get();
            if (!protectedThis) {
                for (auto& key : opened) {
                    if (key.connection)
                        key.connection->close();
                }
                return;
            }
            protectedThis->m_looking = false;
            // A key pulled out is a new key when it comes back.
            std::erase_if(protectedThis->m_keys, [&](auto& name) { return !present.contains(name); });
            auto census = std::to_string(devices) + " USB device" + (devices == 1 ? "" : "s") + ", " + std::to_string(hidInterfaces) + " HID interface"
                + (hidInterfaces == 1 ? "" : "s") + ", " + std::to_string(keyCount) + " security key" + (keyCount == 1 ? "" : "s");
            if (census != protectedThis->m_lastCensus) {
                std::fprintf(stderr, "Summit security keys: %s\n", census.c_str());
                protectedThis->m_lastCensus = WTF::move(census);
            }
            for (auto& key : opened) {
                // A key that could not be opened is not tried again until it
                // is plugged in again.
                protectedThis->m_keys.insert(key.name);
                if (!key.connection) {
                    std::fprintf(stderr, "Summit security keys: %04x:%04x \"%s\" could not be opened (error %d)\n", key.vendorId, key.productId, key.product.c_str(), static_cast<int>(key.error));
                    continue;
                }
                std::fprintf(stderr, "Summit security keys: found %04x:%04x \"%s\"\n", key.vendorId, key.productId, key.product.c_str());
                protectedThis->getInfo(CtapHidDriver::create(HidConnection::create(WTF::move(key.connection), key.identifier)));
            }
            RunLoop::mainSingleton().dispatchAfter(lookInterval, [weakThis = WTF::move(weakThis)] {
                if (RefPtr protectedThis = weakThis.get())
                    protectedThis->lookForKeys();
            });
        });
    });
}

} // namespace WebKit

#endif // ENABLE(WEB_AUTHN) && PLATFORM(HAIKU)
