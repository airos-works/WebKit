/* Copyright (C) 2026 KunanyiOS contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIProxy.h"
#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
#include "WebExtensionAPINamespace.h"
#include "WebExtensionContextProxy.h"

namespace WebKit {
WebExtensionAPIPrivacySetting& WebExtensionAPIProxy::settings()
{
    // The setting "proxy.settings": get/set/clear go to the browser as the
    // privacy settings do (WebExtensionContext::privacyGet/privacyUpdate).
    if (!m_settings)
        m_settings = WebExtensionAPIPrivacySetting::create(*this, "proxy"_s, "settings"_s);
    return *m_settings;
}
WebExtensionAPIEvent& WebExtensionAPIProxy::onProxyError()
{
    if (!m_onProxyError)
        m_onProxyError = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::ProxyOnErrorHaiku);
    return *m_onProxyError;
}
WebExtensionAPIEvent& WebExtensionAPIProxy::onError()
{
    if (!m_onError)
        m_onError = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::ProxyOnErrorHaiku);
    return *m_onError;
}
void WebExtensionAPIProxy::dispatchChanged(const String& detailsJSON)
{
    if (m_settings)
        m_settings->dispatchChanged(detailsJSON);
}
}
#endif
