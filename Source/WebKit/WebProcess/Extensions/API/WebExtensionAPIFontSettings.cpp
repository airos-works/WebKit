/* Copyright (C) 2026 Summit contributors. SPDX-License-Identifier: BSD-2-Clause */
#include "config.h"
#include "WebExtensionAPIFontSettings.h"

#if ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)

#include "WebExtensionAPINamespacesHaiku.h"
#include "WebExtensionContextProxy.h"
#include "WebExtensionUtilities.h"
#include <wtf/text/MakeString.h>

namespace WebKit {

void WebExtensionAPIFontSettings::send(ASCIILiteral method, RefPtr<JSON::Value> details, bool required, Ref<WebExtensionCallbackHandler>&& callback, String& exception)
{
    RefPtr object = extensionNamespaceDetailsHaiku(WTF::move(details), "details"_s, required, exception);
    if (!object)
        return;
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), makeString("fontSettings."_s, method), object.releaseNonNull(), WTF::move(callback));
}

#define SUMMIT_FONT_SETTINGS_METHOD(name, required) \
    void WebExtensionAPIFontSettings::name(RefPtr<JSON::Value> details, Ref<WebExtensionCallbackHandler>&& callback, String& exception) \
    { \
        send(#name ## _s, WTF::move(details), required, WTF::move(callback), exception); \
    }

SUMMIT_FONT_SETTINGS_METHOD(getFont, true)
SUMMIT_FONT_SETTINGS_METHOD(setFont, true)
SUMMIT_FONT_SETTINGS_METHOD(clearFont, true)
SUMMIT_FONT_SETTINGS_METHOD(getDefaultFontSize, false)
SUMMIT_FONT_SETTINGS_METHOD(setDefaultFontSize, true)
SUMMIT_FONT_SETTINGS_METHOD(clearDefaultFontSize, false)
SUMMIT_FONT_SETTINGS_METHOD(getDefaultFixedFontSize, false)
SUMMIT_FONT_SETTINGS_METHOD(setDefaultFixedFontSize, true)
SUMMIT_FONT_SETTINGS_METHOD(clearDefaultFixedFontSize, false)
SUMMIT_FONT_SETTINGS_METHOD(getMinimumFontSize, false)
SUMMIT_FONT_SETTINGS_METHOD(setMinimumFontSize, true)
SUMMIT_FONT_SETTINGS_METHOD(clearMinimumFontSize, false)

#undef SUMMIT_FONT_SETTINGS_METHOD

void WebExtensionAPIFontSettings::getFontList(Ref<WebExtensionCallbackHandler>&& callback)
{
    sendExtensionNamespaceMessageHaiku(extensionContext().identifier(), "fontSettings.getFontList"_s, JSON::Object::create(), WTF::move(callback));
}

RefPtr<JSON::Object> WebExtensionAPIFontSettings::genericFamilies()
{
    Ref object = JSON::Object::create();
    for (auto family : { "standard"_s, "sansserif"_s, "serif"_s, "fixed"_s, "cursive"_s, "fantasy"_s, "math"_s })
        object->setString(String(family).convertToASCIIUppercase(), family);
    return object;
}

// Chrome's ISO 15924 script codes (chrome-types 0.1.468); Summit sets fonts only for Zyyy.
RefPtr<JSON::Object> WebExtensionAPIFontSettings::scriptCodes()
{
    Ref object = JSON::Object::create();
    for (auto code : { "Afak"_s, "Arab"_s, "Aran"_s, "Armi"_s, "Armn"_s, "Avst"_s, "Bali"_s, "Bamu"_s, "Bass"_s, "Batk"_s, "Beng"_s, "Blis"_s, "Bopo"_s, "Brah"_s, "Brai"_s, "Bugi"_s, "Buhd"_s, "Cakm"_s, "Cans"_s, "Cari"_s, "Cham"_s, "Cher"_s, "Cirt"_s, "Copt"_s, "Cprt"_s, "Cyrl"_s, "Cyrs"_s, "Deva"_s, "Dsrt"_s, "Dupl"_s, "Egyd"_s, "Egyh"_s, "Egyp"_s, "Elba"_s, "Ethi"_s, "Geor"_s, "Geok"_s, "Glag"_s, "Goth"_s, "Gran"_s, "Grek"_s, "Gujr"_s, "Guru"_s, "Hang"_s, "Hani"_s, "Hano"_s, "Hans"_s, "Hant"_s, "Hebr"_s, "Hluw"_s, "Hmng"_s, "Hung"_s, "Inds"_s, "Ital"_s, "Java"_s, "Jpan"_s, "Jurc"_s, "Kali"_s, "Khar"_s, "Khmr"_s, "Khoj"_s, "Knda"_s, "Kpel"_s, "Kthi"_s, "Lana"_s, "Laoo"_s, "Latf"_s, "Latg"_s, "Latn"_s, "Lepc"_s, "Limb"_s, "Lina"_s, "Linb"_s, "Lisu"_s, "Loma"_s, "Lyci"_s, "Lydi"_s, "Mand"_s, "Mani"_s, "Maya"_s, "Mend"_s, "Merc"_s, "Mero"_s, "Mlym"_s, "Moon"_s, "Mong"_s, "Mroo"_s, "Mtei"_s, "Mymr"_s, "Narb"_s, "Nbat"_s, "Nkgb"_s, "Nkoo"_s, "Nshu"_s, "Ogam"_s, "Olck"_s, "Orkh"_s, "Orya"_s, "Osma"_s, "Palm"_s, "Perm"_s, "Phag"_s, "Phli"_s, "Phlp"_s, "Phlv"_s, "Phnx"_s, "Plrd"_s, "Prti"_s, "Rjng"_s, "Roro"_s, "Runr"_s, "Samr"_s, "Sara"_s, "Sarb"_s, "Saur"_s, "Sgnw"_s, "Shaw"_s, "Shrd"_s, "Sind"_s, "Sinh"_s, "Sora"_s, "Sund"_s, "Sylo"_s, "Syrc"_s, "Syre"_s, "Syrj"_s, "Syrn"_s, "Tagb"_s, "Takr"_s, "Tale"_s, "Talu"_s, "Taml"_s, "Tang"_s, "Tavt"_s, "Telu"_s, "Teng"_s, "Tfng"_s, "Tglg"_s, "Thaa"_s, "Thai"_s, "Tibt"_s, "Tirh"_s, "Ugar"_s, "Vaii"_s, "Visp"_s, "Wara"_s, "Wole"_s, "Xpeo"_s, "Xsux"_s, "Yiii"_s, "Zmth"_s, "Zsym"_s, "Zyyy"_s })
        object->setString(String(code).convertToASCIIUppercase(), code);
    return object;
}

RefPtr<JSON::Object> WebExtensionAPIFontSettings::levelsOfControl()
{
    Ref object = JSON::Object::create();
    for (auto level : { "not_controllable"_s, "controlled_by_other_extensions"_s, "controllable_by_this_extension"_s, "controlled_by_this_extension"_s })
        object->setString(String(level).convertToASCIIUppercase(), level);
    return object;
}

WebExtensionAPIEvent& WebExtensionAPIFontSettings::onFontChanged()
{
    if (!m_onFontChanged)
        m_onFontChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::FontSettingsOnFontChangedHaiku);
    return *m_onFontChanged;
}

WebExtensionAPIEvent& WebExtensionAPIFontSettings::onDefaultFontSizeChanged()
{
    if (!m_onDefaultFontSizeChanged)
        m_onDefaultFontSizeChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::FontSettingsOnDefaultFontSizeChangedHaiku);
    return *m_onDefaultFontSizeChanged;
}

WebExtensionAPIEvent& WebExtensionAPIFontSettings::onDefaultFixedFontSizeChanged()
{
    if (!m_onDefaultFixedFontSizeChanged)
        m_onDefaultFixedFontSizeChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::FontSettingsOnDefaultFixedFontSizeChangedHaiku);
    return *m_onDefaultFixedFontSizeChanged;
}

WebExtensionAPIEvent& WebExtensionAPIFontSettings::onMinimumFontSizeChanged()
{
    if (!m_onMinimumFontSizeChanged)
        m_onMinimumFontSizeChanged = WebExtensionAPIEvent::create(*this, WebExtensionEventListenerType::FontSettingsOnMinimumFontSizeChangedHaiku);
    return *m_onMinimumFontSizeChanged;
}

} // namespace WebKit

#endif // ENABLE(WK_WEB_EXTENSIONS) && USE(SUMMIT_EXTENSIONS)
