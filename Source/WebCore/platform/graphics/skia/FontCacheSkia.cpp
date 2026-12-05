/*
 * Copyright (C) 2024 Igalia S.L.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "FontCache.h"

#include "Font.h"
#include "FontCustomPlatformData.h"
#include "FontDescription.h"
#include "StyleFontSizeFunctions.h"
#include <limits>
#include <wtf/Assertions.h>
#include <wtf/MonotonicTime.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <wtf/HashSet.h>
#include <wtf/Lock.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/text/StringHash.h>
#include <wtf/text/CString.h>
#include <wtf/text/CharacterProperties.h>
#include <wtf/unicode/CharacterNames.h>

#if PLATFORM(GTK) || (PLATFORM(WPE) && ENABLE(WPE_PLATFORM))
#include "SystemSettings.h"
#endif

#if PLATFORM(HAIKU)
#include <fontconfig/fontconfig.h>
#include <interface/Font.h>
#include <string>
#endif

WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <skia/ports/SkFontScanner_FreeType.h>

#if OS(ANDROID)
#include <skia/ports/SkFontMgr_android.h>
#elif PLATFORM(WIN)
#include <dwrite.h>
#include <skia/ports/SkTypeface_win.h>
#else
#include <skia/ports/SkFontMgr_fontconfig.h>
#endif
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END

#if OS(ANDROID) && USE(SUMMIT)
#include <cstdlib>
#include <string>
#endif

namespace WebCore {

void FontCache::platformInit()
{
}

SkFontMgr& FontCache::fontManager() const
{
    if (!m_fontManager) {
#if OS(ANDROID)
#if USE(SUMMIT)
        // SUMMIT_ANDROID_FONTS_XML=/dir/fonts.xml: families (fonts.xml's format, font files beside it) used before
        // the system's, to see a page with another device's fonts (an OPPO phone's sans-serif on the emulator).
        if (const char* fontsXml = std::getenv("SUMMIT_ANDROID_FONTS_XML"); fontsXml && *fontsXml) {
            static std::string basePath;
            basePath = std::string(fontsXml);
            basePath.erase(basePath.rfind('/') + 1);
            SkFontMgr_Android_CustomFonts custom { SkFontMgr_Android_CustomFonts::kPreferCustom, basePath.c_str(), fontsXml, nullptr, false };
            m_fontManager = SkFontMgr_New_Android(&custom, SkFontScanner_Make_FreeType());
        }
        if (!m_fontManager)
#endif
        m_fontManager = SkFontMgr_New_Android(nullptr, SkFontScanner_Make_FreeType());
#elif OS(WINDOWS)
        auto result = createDWriteFactory();
        m_fontManager = SkFontMgr_New_DirectWrite(result.factory.get(), result.fontCollection.get());
#else
        m_fontManager = SkFontMgr_New_FontConfig(FcConfigReference(nullptr), SkFontScanner_Make_FreeType());
#endif
    }
    RELEASE_ASSERT(m_fontManager);
    return *m_fontManager.get();
}

static SkFontStyle skiaFontStyle(const FontDescription& fontDescription)
{
    int skWeight = SkFontStyle::kNormal_Weight;
    auto weight = fontDescription.weight();
    if (weight > FontSelectionValue(SkFontStyle::kInvisible_Weight) && weight <= FontSelectionValue(SkFontStyle::kExtraBlack_Weight))
        skWeight = static_cast<int>(weight);

    int skWidth = SkFontStyle::kNormal_Width;
    auto width = fontDescription.width();
    if (width <= ultraCondensedWidthValue())
        skWidth = SkFontStyle::kUltraCondensed_Width;
    else if (width <= extraCondensedWidthValue())
        skWidth = SkFontStyle::kExtraCondensed_Width;
    else if (width <= condensedWidthValue())
        skWidth = SkFontStyle::kCondensed_Width;
    else if (width <= semiCondensedWidthValue())
        skWidth = SkFontStyle::kSemiCondensed_Width;
    else if (width >= semiExpandedWidthValue())
        skWidth = SkFontStyle::kSemiExpanded_Width;
    else if (width >= expandedWidthValue())
        skWidth = SkFontStyle::kExpanded_Width;
    if (width >= extraExpandedWidthValue())
        skWidth = SkFontStyle::kExtraExpanded_Width;
    if (width >= ultraExpandedWidthValue())
        skWidth = SkFontStyle::kUltraExpanded_Width;

    SkFontStyle::Slant skSlant = SkFontStyle::kUpright_Slant;
    if (auto fontStyleSlope = fontDescription.fontStyleSlope()) {
        if (fontStyleSlope.value() > normalItalicValue() && fontStyleSlope.value() <= italicThreshold())
            skSlant = SkFontStyle::kItalic_Slant;
        else if (fontStyleSlope.value() > italicThreshold())
            skSlant = SkFontStyle::kOblique_Slant;
    }

    return SkFontStyle(skWeight, skWidth, skSlant);
}

static std::pair<bool, bool> computeSynthesisProperties(const SkTypeface& typeface, const FontDescription& fontDescription, OptionSet<FontLookupOptions> synthesisOptions)
{
    if (FontPlatformData::skiaTypefaceHasAnySupportedColorTable(typeface))
        return { false, false };

    bool allowsSyntheticBold = fontDescription.hasAutoFontSynthesisWeight() && !synthesisOptions.contains(FontLookupOptions::DisallowBoldSynthesis);
    bool syntheticBold = allowsSyntheticBold && isFontWeightBold(fontDescription.weight()) && !typeface.isBold();
    bool allowsSyntheticOblique = fontDescription.allowsItalicOrObliqueFontSynthesisStyle() && !synthesisOptions.contains(FontLookupOptions::DisallowObliqueSynthesis);
    bool syntheticOblique = allowsSyntheticOblique && isItalic(fontDescription.fontStyleSlope()) && !typeface.isItalic();
    return { syntheticBold, syntheticOblique };
}

RefPtr<Font> FontCache::systemFallbackForCharacterCluster(const FontDescription& description, const Font&, IsForPlatformFont, PreferColoredFont preferColoredFont, StringView stringView)
{
    auto codePoints = stringView.codePoints();
    auto codePointsIterator = codePoints.begin();
    char32_t baseCharacter = *codePointsIterator;
    ++codePointsIterator;
    if (isDefaultIgnorableCodePoint(baseCharacter) || isPrivateUseAreaCharacter(baseCharacter))
        return nullptr;

    bool isEmoji = (codePointsIterator != codePoints.end() && *codePointsIterator == emojiVariationSelector) || preferColoredFont == PreferColoredFont::Yes;

#if OS(ANDROID) || PLATFORM(WIN)
    // FIXME: handle locale.
    Vector<const char*, 1> bcp47;
    if (isEmoji)
        bcp47.append("und-Zsye");
    auto typeface = fontManager().matchFamilyStyleCharacter(nullptr, { }, bcp47.mutableSpan().data(), bcp47.size(), baseCharacter);
#else
    auto typeface = m_skiaSystemFallbackFontCache.fontForCharacterCluster(isEmoji ? "und-Zsye"_s : description.usedLocale(), stringView);
#endif
    if (!typeface)
        return nullptr;

    auto features = computeFeatures(description, { });
    auto [syntheticBold, syntheticOblique] = computeSynthesisProperties(*typeface, description, { });

    // @font-face size-adjust does not affect fallback font sizes, but font-size-adjust does.
    // We initialize FontPlatformData with the computed size, then apply font-size-adjust if required.
    auto size = description.usedSize();
    FontPlatformData alternateFontData(WTF::move(typeface), size, syntheticBold, syntheticOblique, description.orientation(), description.widthVariant(), description.textRenderingMode(), WTF::move(features));
    alternateFontData.updateSizeWithFontSizeAdjust(description.fontSizeAdjust(), size);

    return fontForPlatformData(alternateFontData);
}

Vector<String> FontCache::systemFontFamilies()
{
    auto& manager = fontManager();
    int count = manager.countFamilies();
    Vector<String> fontFamilies(ReserveCapacityTag { }, count);
    for (int i = 0; i < count; ++i) {
        SkString familyName;
        manager.getFamilyName(i, &familyName);
        fontFamilies.append(String::fromUTF8(familyName.data()));
    }
    return fontFamilies;
}

bool FontCache::isSystemFontForbiddenForEditing(const String&)
{
    return false;
}

Ref<Font> FontCache::lastResortFallbackFont(const FontDescription& fontDescription)
{
#if PLATFORM(WIN)
    const auto defaultFontName = "Times New Roman"_s;
#elif USE(SUMMIT)
    // The system's plain font: a serif last resort looks like the wrong font
    // on every page that reached it.
    const auto defaultFontName = "sans-serif"_s;
#else
    const auto defaultFontName = "serif"_s;
#endif
    if (RefPtr<Font> font = fontForFamily(fontDescription, defaultFontName))
        return font.releaseNonNull();

    // Passing nullptr as family name makes Skia use a weak match.
    auto typeface = fontManager().matchFamilyStyle(nullptr, skiaFontStyle(fontDescription));
#if USE(SUMMIT)
    // A style no installed face offers makes both lookups above fail; any
    // real face beats the empty one.
    for (auto* family : { "sans-serif", "monospace" }) {
        if (!typeface)
            typeface = fontManager().matchFamilyStyle(family, SkFontStyle());
    }
#endif
    if (!typeface) {
        // LastResort is guaranteed to be non-null, so fallback to empty font with not glyphs.
        typeface = SkTypeface::MakeEmpty();
    }

    auto size = fontDescription.usedSize();
#if USE(SUMMIT)
    // The empty face at size zero is the font cache's empty hash key: using it
    // for a zero-size element (common in ad and icon CSS) crashed the web
    // process in FontCache::fontForPlatformData. It draws nothing at any size.
    if (!size && !typeface->countGlyphs())
        size = std::numeric_limits<float>::min();
#endif
    auto [syntheticBold, syntheticOblique] = computeSynthesisProperties(*typeface, fontDescription, { });
    FontPlatformData platformData(WTF::move(typeface), size, syntheticBold, syntheticOblique,
        fontDescription.orientation(), fontDescription.widthVariant(), fontDescription.textRenderingMode(), computeFeatures(fontDescription, { }));
    return fontForPlatformData(platformData);
}

Vector<FontSelectionCapabilities> FontCache::getFontSelectionCapabilitiesInFamily(const AtomString&, AllowUserInstalledFonts)
{
    return { };
}

#if PLATFORM(GTK) || (PLATFORM(WPE) && ENABLE(WPE_PLATFORM))
static bool isSystemUIFamilyFont(const String& family)
{
    return family == "-webkit-system-font"_s
        || family == "-webkit-system-ui"_s
        || family == "system-font"_s
        || family == "system-ui"_s
        || family == "ui-sans-serif"_s;
}
#endif

static AtomString getFamilyNameStringFromFamily(const AtomString& family)
{
#if PLATFORM(GTK) || (PLATFORM(WPE) && ENABLE(WPE_PLATFORM))
    if (isSystemUIFamilyFont(family))
        return AtomString { SystemSettings::singleton().defaultSystemFont() };
#endif

    // If we're creating a fallback font (e.g. "-webkit-monospace"), convert the name into
    // the fallback name (like "monospace") that fontconfig understands.
    if (family.length() && !family.startsWith("-webkit-"_s))
        return family;

    if (family == *familyNamesData->at(FamilyNamesIndex::StandardFamily) || family == *familyNamesData->at(FamilyNamesIndex::SerifFamily))
        return "serif"_s;
    if (family == *familyNamesData->at(FamilyNamesIndex::SansSerifFamily))
        return "sans-serif"_s;
    if (family == *familyNamesData->at(FamilyNamesIndex::MonospaceFamily))
        return "monospace"_s;
    if (family == *familyNamesData->at(FamilyNamesIndex::CursiveFamily))
        return "cursive"_s;
    if (family == *familyNamesData->at(FamilyNamesIndex::FantasyFamily))
        return "fantasy"_s;
    if (family == *familyNamesData->at(FamilyNamesIndex::MathFamily))
        return "math"_s;

    return emptyAtom();
}

Vector<hb_feature_t> FontCache::computeFeatures(const FontDescription& fontDescription, const FontCreationContext& fontCreationContext)
{
    FeaturesMap featuresToBeApplied;

    // 7.2. Feature precedence
    // https://www.w3.org/TR/css-fonts-3/#feature-precedence

    // 1. Font features enabled by default, including features required for a given script.

    // FIXME: optical sizing.

    // 2. If the font is defined via an @font-face rule, the font features implied by the
    //    font-feature-settings descriptor in the @font-face rule.
    if (fontCreationContext.fontFaceFeatures()) {
        for (auto& fontFaceFeature : *fontCreationContext.fontFaceFeatures())
            featuresToBeApplied.set(fontFaceFeature.tag(), fontFaceFeature.value());
    }

    // 3. Font features implied by the value of the ‘font-variant’ property, the related ‘font-variant’
    //    subproperties and any other CSS property that uses OpenType features.
    for (auto& newFeature : computeFeatureSettingsFromVariants(fontDescription.variantSettings(), fontCreationContext.fontFeatureValues()))
        featuresToBeApplied.set(newFeature.key, newFeature.value);

    // 4. Feature settings determined by properties other than ‘font-variant’ or ‘font-feature-settings’.
    bool optimizeSpeed = fontDescription.textRenderingMode() == TextRenderingMode::OptimizeSpeed;
    bool shouldDisableLigaturesForSpacing = fontDescription.shouldDisableLigaturesForSpacing();

    // clig and liga are on by default in HarfBuzz.
    auto commonLigatures = fontDescription.variantCommonLigatures();
    if (shouldDisableLigaturesForSpacing || (commonLigatures == FontVariantLigatures::No || (commonLigatures == FontVariantLigatures::Normal && optimizeSpeed))) {
        featuresToBeApplied.set(fontFeatureTag("liga"), 0);
        featuresToBeApplied.set(fontFeatureTag("clig"), 0);
    }

    if (shouldDisableLigaturesForSpacing) {
        featuresToBeApplied.set(fontFeatureTag("dlig"), 0);
        featuresToBeApplied.set(fontFeatureTag("hlig"), 0);
    } else {
        auto discretionaryLigatures = fontDescription.variantDiscretionaryLigatures();
        if (discretionaryLigatures == FontVariantLigatures::Yes)
            featuresToBeApplied.set(fontFeatureTag("dlig"), 1);

        auto historicalLigatures = fontDescription.variantHistoricalLigatures();
        if (historicalLigatures == FontVariantLigatures::Yes)
            featuresToBeApplied.set(fontFeatureTag("hlig"), 1);
    }

    // calt is on by default in HarfBuzz.
    auto contextualAlternates = fontDescription.variantContextualAlternates();
    if (shouldDisableLigaturesForSpacing || (contextualAlternates == FontVariantLigatures::No || (contextualAlternates == FontVariantLigatures::Normal && optimizeSpeed)))
        featuresToBeApplied.set(fontFeatureTag("calt"), 0);

    switch (fontDescription.widthVariant()) {
    case FontWidthVariant::RegularWidth:
        break;
    case FontWidthVariant::HalfWidth:
        featuresToBeApplied.set(fontFeatureTag("hwid"), 1);
        break;
    case FontWidthVariant::ThirdWidth:
        featuresToBeApplied.set(fontFeatureTag("twid"), 1);
        break;
    case FontWidthVariant::QuarterWidth:
        featuresToBeApplied.set(fontFeatureTag("qwid"), 1);
        break;
    }

    switch (fontDescription.variantEastAsianVariant()) {
    case FontVariantEastAsianVariant::Normal:
        break;
    case FontVariantEastAsianVariant::Jis78:
        featuresToBeApplied.set(fontFeatureTag("jp78"), 1);
        break;
    case FontVariantEastAsianVariant::Jis83:
        featuresToBeApplied.set(fontFeatureTag("jp83"), 1);
        break;
    case FontVariantEastAsianVariant::Jis90:
        featuresToBeApplied.set(fontFeatureTag("jp90"), 1);
        break;
    case FontVariantEastAsianVariant::Jis04:
        featuresToBeApplied.set(fontFeatureTag("jp04"), 1);
        break;
    case FontVariantEastAsianVariant::Simplified:
        featuresToBeApplied.set(fontFeatureTag("smpl"), 1);
        break;
    case FontVariantEastAsianVariant::Traditional:
        featuresToBeApplied.set(fontFeatureTag("trad"), 1);
        break;
    }

    switch (fontDescription.variantEastAsianWidth()) {
    case FontVariantEastAsianWidth::Normal:
        break;
    case FontVariantEastAsianWidth::Full:
        featuresToBeApplied.set(fontFeatureTag("fwid"), 1);
        break;
    case FontVariantEastAsianWidth::Proportional:
        featuresToBeApplied.set(fontFeatureTag("pwid"), 1);
        break;
    }

    switch (fontDescription.variantEastAsianRuby()) {
    case FontVariantEastAsianRuby::Normal:
        break;
    case FontVariantEastAsianRuby::Yes:
        featuresToBeApplied.set(fontFeatureTag("ruby"), 1);
        break;
    }

    switch (fontDescription.variantNumericFigure()) {
    case FontVariantNumericFigure::Normal:
        break;
    case FontVariantNumericFigure::LiningNumbers:
        featuresToBeApplied.set(fontFeatureTag("lnum"), 1);
        break;
    case FontVariantNumericFigure::OldStyleNumbers:
        featuresToBeApplied.set(fontFeatureTag("onum"), 1);
        break;
    }

    switch (fontDescription.variantNumericSpacing()) {
    case FontVariantNumericSpacing::Normal:
        break;
    case FontVariantNumericSpacing::ProportionalNumbers:
        featuresToBeApplied.set(fontFeatureTag("pnum"), 1);
        break;
    case FontVariantNumericSpacing::TabularNumbers:
        featuresToBeApplied.set(fontFeatureTag("tnum"), 1);
        break;
    }

    switch (fontDescription.variantNumericFraction()) {
    case FontVariantNumericFraction::Normal:
        break;
    case FontVariantNumericFraction::DiagonalFractions:
        featuresToBeApplied.set(fontFeatureTag("frac"), 1);
        break;
    case FontVariantNumericFraction::StackedFractions:
        featuresToBeApplied.set(fontFeatureTag("afrc"), 1);
        break;
    }

    if (fontDescription.variantNumericOrdinal() == FontVariantNumericOrdinal::Yes)
        featuresToBeApplied.set(fontFeatureTag("ordn"), 1);

    if (fontDescription.variantNumericSlashedZero() == FontVariantNumericSlashedZero::Yes)
        featuresToBeApplied.set(fontFeatureTag("zero"), 1);

    // 5. Font features implied by the value of ‘font-feature-settings’ property.
    for (auto& newFeature : fontDescription.featureSettings())
        featuresToBeApplied.set(newFeature.tag(), newFeature.value());

    if (featuresToBeApplied.isEmpty())
        return { };

    Vector<hb_feature_t> features(ReserveCapacityTag { }, featuresToBeApplied.size());
    for (const auto& iter : featuresToBeApplied)
        features.append({ HB_TAG(iter.key[0], iter.key[1], iter.key[2], iter.key[3]), static_cast<uint32_t>(iter.value), 0, static_cast<unsigned>(-1) });
    return features;
}

static bool isUnsupportedFamilyFont(const AtomString& family)
{
    return family == "-apple-system"
        || family == "-apple-system-font";
}

#if PLATFORM(HAIKU)
static String haikuSystemFontFamily(const BFont* font)
{
    font_family family;
    font_style style;
    font->GetFamilyAndStyle(&family, &style);
    return String::fromUTF8(family);
}

// Families a page names that no installed font carries by that name. The CSS
// system families (system-ui, ui-monospace, ...) mean the platform's own fonts,
// which on Haiku are the plain and fixed system fonts. The generic families
// (serif, monospace, ...) fontconfig resolves only through its alias
// configuration, and an installation can lack that: the fontconfig 2.18
// package on air/OS x86_64 links /boot/system/settings/fonts/conf.d to files
// that are not there, so "monospace" matched nothing, every family of
// GitHub's comment box failed, and the box fell to the last-resort serif.
// These lists stand in for the aliases, in the order fontconfig prefers.
static Vector<String> haikuFamilyCandidates(const String& family)
{
    auto sans = [] {
        return Vector<String> { haikuSystemFontFamily(be_plain_font), "Noto Sans"_s, "DejaVu Sans"_s, "Liberation Sans"_s, "Arial"_s };
    };
    auto mono = [] {
        return Vector<String> { haikuSystemFontFamily(be_fixed_font), "Noto Sans Mono"_s, "DejaVu Sans Mono"_s, "Liberation Mono"_s, "Noto Mono"_s, "Courier New"_s };
    };
    auto withSans = [&](Vector<String>&& first) {
        first.appendVector(sans());
        return first;
    };
    for (auto name : { "sans-serif"_s, "system-ui"_s, "ui-sans-serif"_s, "ui-rounded"_s, "-webkit-system-font"_s, "-webkit-system-ui"_s, "system-font"_s, "cursive"_s, "fantasy"_s }) {
        if (equalIgnoringASCIICase(family, name))
            return sans();
    }
    if (equalIgnoringASCIICase(family, "monospace"_s) || equalIgnoringASCIICase(family, "ui-monospace"_s))
        return mono();
    if (equalIgnoringASCIICase(family, "serif"_s) || equalIgnoringASCIICase(family, "ui-serif"_s))
        return withSans({ "Noto Serif"_s, "DejaVu Serif"_s, "Liberation Serif"_s, "Times New Roman"_s });
    if (equalIgnoringASCIICase(family, "math"_s))
        return withSans({ "Noto Sans Math"_s, "STIX Two Math"_s, "Latin Modern Math"_s });
    if (equalIgnoringASCIICase(family, "emoji"_s))
        return withSans({ "Noto Color Emoji"_s, "Noto Emoji"_s, "Twemoji"_s });
    return { };
}

// Families no installed font has, by name or through fontconfig's aliases.
// fontconfig's match scores every installed font (4-5 ms a call on the ROCK
// 5), and a page's font stack names several missing families (-apple-system,
// "Segoe UI", Roboto, ...) at each weight and style it uses: a new web
// process took 283 ms from commit to first layout on such a page, 64 with
// this. A family missing at one style is missing at all, so each is looked
// for once.
static Lock s_missingFamiliesLockHaiku;
static HashSet<String, ASCIICaseInsensitiveHash>& missingFamiliesHaiku() WTF_REQUIRES_LOCK(s_missingFamiliesLockHaiku)
{
    static NeverDestroyed<HashSet<String, ASCIICaseInsensitiveHash>> families;
    return families;
}

// Whether fontconfig can match the family at all: an installed font has it as
// a family name, or the configuration binds it strongly to one (a metric
// alias such as Arial -> Liberation Sans), as Skia's match requires. Asked
// before the match: every new web process otherwise paid 5 ms on the ROCK 5
// for each family a page names that is not installed (Wikipedia: Linux
// Libertine, Georgia, Times, Times New Roman and Source Serif 4, 26 ms of
// its first layout). SUMMIT_FONT_FAMILY_PRECHECK=0 always matches.
static bool haikuFamilyMayMatch(const String& family)
{
    static const bool enabled = [] {
        const char* value = getenv("SUMMIT_FONT_FAMILY_PRECHECK");
        return !value || strcmp(value, "0");
    }();
    if (!enabled)
        return true;
    static Lock lock;
    static NeverDestroyed<HashSet<String, ASCIICaseInsensitiveHash>> installed;
    static bool listed = false;
    {
        Locker locker { lock };
        if (!listed) {
            listed = true;
            if (FcFontSet* fonts = FcConfigGetFonts(nullptr, FcSetSystem)) {
                for (int i = 0; i < fonts->nfont; ++i) {
                    FcChar8* name = nullptr;
                    for (int index = 0; FcPatternGetString(fonts->fonts[i], FC_FAMILY, index, &name) == FcResultMatch; ++index)
                        installed->add(String::fromUTF8(reinterpret_cast<const char*>(name)));
                }
            }
            // No font list (fontconfig not initialized yet): no shortcut.
            if (installed->isEmpty())
                listed = false;
        }
        if (installed->isEmpty() || installed->contains(family))
            return true;
    }
    FcPattern* pattern = FcPatternCreate();
    if (!pattern)
        return true;
    auto utf8 = makeUTF8CString(family);
    FcPatternAddString(pattern, FC_FAMILY, reinterpret_cast<const FcChar8*>(utf8.data()));
    FcConfigSubstitute(nullptr, pattern, FcMatchPattern);
    bool mayMatch = false;
    FcValue value;
    FcValueBinding binding;
    for (int index = 0; !mayMatch && FcPatternGetWithBinding(pattern, FC_FAMILY, index, &value, &binding) == FcResultMatch; ++index) {
        if (binding == FcValueBindingWeak || value.type != FcTypeString)
            continue;
        String name = String::fromUTF8(reinterpret_cast<const char*>(value.u.s));
        Locker locker { lock };
        mayMatch = installed->contains(name);
    }
    FcPatternDestroy(pattern);
    return mayMatch;
}

static sk_sp<SkTypeface> haikuMatchKnownFamilyStyle(SkFontMgr& manager, const String& family, const SkFontStyle& style)
{
    {
        Locker locker { s_missingFamiliesLockHaiku };
        if (missingFamiliesHaiku().contains(family))
            return nullptr;
    }
    // The generic families resolve through fontconfig's aliases; anything
    // else that cannot match is missing without a match.
    if (haikuFamilyCandidates(family).isEmpty() && !haikuFamilyMayMatch(family)) {
        Locker locker { s_missingFamiliesLockHaiku };
        missingFamiliesHaiku().add(family);
        return nullptr;
    }
    // SUMMIT_FONT_MATCH_TRACE=1: each fontconfig match, what it asked for and its time.
    static const bool traces = [] {
        const char* value = getenv("SUMMIT_FONT_MATCH_TRACE");
        return value && !strcmp(value, "1");
    }();
    auto start = traces ? MonotonicTime::now() : MonotonicTime { };
    auto utf8 = makeUTF8CString(family);
    auto typeface = manager.matchFamilyStyle(utf8.legacyCStringPointer(), style);
    if (traces) {
        fprintf(stderr, "Summit font match: pid %d \"%s\" weight %d width %d slant %d -> %s in %.1f ms\n", getpid(), utf8.legacyCStringPointer(),
            style.weight(), style.width(), static_cast<int>(style.slant()), typeface ? "found" : "missing", (MonotonicTime::now() - start).milliseconds());
    }
    if (!typeface) {
        Locker locker { s_missingFamiliesLockHaiku };
        missingFamiliesHaiku().add(family);
    }
    return typeface;
}

static void forgetMissingFamiliesHaiku()
{
    Locker locker { s_missingFamiliesLockHaiku };
    missingFamiliesHaiku().clear();
}

// Fingerprinting protection (Summit #323): the families a page may name are
// those every Summit has, the Noto families of Haiku's own font packages
// (/boot/system/data/fonts) and Summit's emoji fonts (the profile's Fonts
// folder, beside FONTCONFIG_FILE), not what the user installed or chose as a
// system font. The generic families resolve to their Noto candidates.
// Glyphs none of a page's fonts has still come from any installed font
// (system fallback), as in Safari.
static bool haikuIsSharedFamily(const String& family)
{
    if (!family.startsWithIgnoringASCIICase("Noto"_s))
        return false;
    static Lock lock;
    static NeverDestroyed<HashSet<String, ASCIICaseInsensitiveHash>> shared;
    static bool listed = false;
    Locker locker { lock };
    if (!listed) {
        std::string profileFonts;
        if (const char* configuration = getenv("FONTCONFIG_FILE")) {
            if (const char* slash = strrchr(configuration, '/'); slash && slash != configuration)
                profileFonts.assign(configuration, slash - configuration + 1);
        }
        auto isShared = [&](const char* path) {
            constexpr char systemFonts[] = "/boot/system/data/fonts/";
            return !strncmp(path, systemFonts, sizeof(systemFonts) - 1)
                || (!profileFonts.empty() && !strncmp(path, profileFonts.c_str(), profileFonts.size()));
        };
        if (FcFontSet* fonts = FcConfigGetFonts(nullptr, FcSetSystem)) {
            for (int i = 0; i < fonts->nfont; ++i) {
                FcChar8* file = nullptr;
                if (FcPatternGetString(fonts->fonts[i], FC_FILE, 0, &file) != FcResultMatch || !isShared(reinterpret_cast<const char*>(file)))
                    continue;
                FcChar8* name = nullptr;
                for (int index = 0; FcPatternGetString(fonts->fonts[i], FC_FAMILY, index, &name) == FcResultMatch; ++index) {
                    auto familyName = String::fromUTF8(reinterpret_cast<const char*>(name));
                    if (familyName.startsWithIgnoringASCIICase("Noto"_s))
                        shared->add(WTF::move(familyName));
                }
            }
        }
        // No font list (fontconfig not initialized yet): ask again later.
        listed = !shared->isEmpty();
    }
    return shared->contains(family);
}

static sk_sp<SkTypeface> haikuMatchFamilyStyle(SkFontMgr& manager, const String& family, const SkFontStyle& style, bool sharedFamiliesOnly = false)
{
    // A system family stands for the system's font, whatever fontconfig says.
    bool systemFamily = false;
    for (auto name : { "system-ui"_s, "ui-sans-serif"_s, "ui-rounded"_s, "ui-monospace"_s, "ui-serif"_s, "-webkit-system-font"_s, "-webkit-system-ui"_s, "system-font"_s }) {
        if (equalIgnoringASCIICase(family, name))
            systemFamily = true;
    }
    auto candidates = haikuFamilyCandidates(family);
    if (sharedFamiliesOnly) {
        // A generic family only through its Noto candidates (fontconfig's
        // aliases may pick an installed font); anything else by its own name.
        if (candidates.isEmpty() && !haikuIsSharedFamily(family))
            return nullptr;
        systemFamily = systemFamily || !candidates.isEmpty();
    }
    if (!systemFamily) {
        if (auto typeface = haikuMatchKnownFamilyStyle(manager, family, style))
            return typeface;
    }
    for (auto& candidate : candidates) {
        if (candidate.isEmpty() || equalIgnoringASCIICase(candidate, family))
            continue;
        if (sharedFamiliesOnly && !haikuIsSharedFamily(candidate))
            continue;
        if (auto typeface = haikuMatchKnownFamilyStyle(manager, candidate, style))
            return typeface;
    }
    return nullptr;
}
#endif

#if OS(ANDROID) && USE(SUMMIT)
// Fingerprinting protection (Summit #323, #350): the families a protected
// page may name are those of AOSP's fonts.xml, which every Android has (the
// device's own fonts may stand behind them), not the families a device maker
// added. Glyphs none of a page's fonts has still come from any installed
// font (system fallback), as in Safari.
static bool androidIsSharedFamily(const String& family)
{
    static constexpr ASCIILiteral shared[] = {
        "sans-serif"_s, "arial"_s, "helvetica"_s, "tahoma"_s, "verdana"_s,
        "sans-serif-thin"_s, "sans-serif-light"_s, "sans-serif-medium"_s, "sans-serif-black"_s,
        "sans-serif-condensed"_s, "sans-serif-condensed-light"_s, "sans-serif-condensed-medium"_s,
        "serif"_s, "serif-bold"_s, "times"_s, "times new roman"_s, "palatino"_s, "georgia"_s, "baskerville"_s,
        "goudy"_s, "fantasy"_s, "ITC Stone Serif"_s,
        "monospace"_s, "sans-serif-monospace"_s, "monaco"_s, "serif-monospace"_s, "courier"_s, "courier new"_s,
        "casual"_s, "cursive"_s, "sans-serif-smallcaps"_s, "source-sans-pro"_s, "source-sans-pro-semi-bold"_s,
        "roboto-flex"_s,
    };
    for (auto name : shared) {
        if (equalIgnoringASCIICase(family, name))
            return true;
    }
    return false;
}
#endif

#if USE(SUMMIT)
sk_sp<SkTypeface> FontCache::matchFamilyStyle(const AtomString& familyName, const SkFontStyle& style, bool sharedFamiliesOnly)
{
    return m_typefaceCache.ensure({ familyName, style, sharedFamiliesOnly }, [&] -> sk_sp<SkTypeface> {
#if PLATFORM(HAIKU)
        return haikuMatchFamilyStyle(fontManager(), familyName, style, sharedFamiliesOnly);
#else
        // Android restricts the families before the match (createFontPlatformData()).
        ASSERT(!sharedFamiliesOnly);
        return fontManager().matchFamilyStyle(makeUTF8CString(familyName.string()).legacyCStringPointer(), style);
#endif
    }).iterator->value;
}
#else
sk_sp<SkTypeface> FontCache::matchFamilyStyle(const AtomString& familyName, const SkFontStyle& style)
{
    return m_typefaceCache.ensure({ familyName, style }, [&] -> sk_sp<SkTypeface> {
#if PLATFORM(HAIKU)
        return haikuMatchFamilyStyle(fontManager(), familyName, style);
#else
        return fontManager().matchFamilyStyle(makeUTF8CString(familyName.string()).legacyCStringPointer(), style);
#endif
    }).iterator->value;
}
#endif

std::unique_ptr<FontPlatformData> FontCache::createFontPlatformData(const FontDescription& fontDescription, const AtomString& family, const FontCreationContext& fontCreationContext, OptionSet<FontLookupOptions> options)
{
    if (isUnsupportedFamilyFont(family))
        return nullptr;
    auto familyName = getFamilyNameStringFromFamily(family);
    auto skFontStyle = skiaFontStyle(fontDescription);
#if PLATFORM(HAIKU) && USE(SUMMIT)
    // Fingerprinting protection (Summit #323): only the families every
    // Summit has; cached apart from the unrestricted matches.
    bool sharedFamiliesOnly = fontDescription.shouldAllowUserInstalledFonts() == AllowUserInstalledFonts::No;
    auto typeface = matchFamilyStyle(familyName, skFontStyle, sharedFamiliesOnly);
#elif OS(ANDROID) && USE(SUMMIT)
    // Fingerprinting protection (Summit #323, #350): only the families every
    // Android has. system-ui and its kin stand for the system's font, as on Haiku.
    if (fontDescription.shouldAllowUserInstalledFonts() == AllowUserInstalledFonts::No) {
        bool systemFamily = false;
#if ENABLE(WPE_PLATFORM)
        systemFamily = isSystemUIFamilyFont(family);
#endif
        if (!systemFamily && !androidIsSharedFamily(familyName))
            return nullptr;
    }
    auto typeface = matchFamilyStyle(familyName, skFontStyle);
#else
    auto typeface = matchFamilyStyle(familyName, skFontStyle);
#endif
    if (!typeface)
        return nullptr;

    auto size = fontDescription.adjustedSizeForFontFace(fontCreationContext.sizeAdjust());
    auto features = computeFeatures(fontDescription, fontCreationContext);
    auto [syntheticBold, syntheticOblique] = computeSynthesisProperties(*typeface, fontDescription, options);
    FontPlatformData platformData(WTF::move(typeface), size, syntheticBold, syntheticOblique, fontDescription.orientation(), fontDescription.widthVariant(), fontDescription.textRenderingMode(), WTF::move(features), fontCreationContext.metricsOverrides());

    platformData.updateSizeWithFontSizeAdjust(fontDescription.fontSizeAdjust(), fontDescription.usedSize());
    auto platformDataUniquePtr = makeUnique<FontPlatformData>(platformData);

    return platformDataUniquePtr;
}

ASCIILiteral FontCache::platformAlternateFamilyName(const String&)
{
    return { };
}

void FontCache::platformReleaseNoncriticalMemory()
{
    for (auto& entry : m_fontCascadeCache.m_entries.values()) {
        entry->fonts->forEachRealizedFont([](const Font& font) {
            if (const auto* customPlatformData = font.platformData().customPlatformData())
                customPlatformData->clearVariationTypefacesCache();
        });
    }
}

void FontCache::platformInvalidate()
{
    m_typefaceCache.clear();
#if PLATFORM(HAIKU)
    forgetMissingFamiliesHaiku();
#endif
}

void FontCache::platformPurgeInactiveFontData()
{
    m_typefaceCache.clear();
    m_harfBuzzFontCache.clear();
#if !OS(ANDROID) && !PLATFORM(WIN)
    m_skiaSystemFallbackFontCache.clear();
#endif
}

} // namespace WebCore
