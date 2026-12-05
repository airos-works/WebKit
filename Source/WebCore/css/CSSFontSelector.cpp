/*
 * Copyright (C) 2007-2021 Apple Inc. All rights reserved.
 *           (C) 2007, 2008 Nikolas Zimmermann <zimmermann@kde.org>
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
#include "CSSFontSelector.h"

#include "CSSCounterStyleRegistry.h"
#include "CSSFontFace.h"
#include "CSSFontFaceSource.h"
#include "CSSFontFeatureValuesRule.h"
#include "CSSPrimitiveValue.h"
#include "CSSPropertyNames.h"
#include "CSSSegmentedFontFace.h"
#include "CSSValueKeywords.h"
#include "CSSValueList.h"
#include "CachedFont.h"
#include "CachedResourceLoader.h"
#include "DocumentSettingsValues.h"
#include "Font.h"
#include "FontCache.h"
#include "FontCascadeDescription.h"
#include "FontFace.h"
#include "FontFaceSet.h"
#include "FontSelectorClient.h"
#include "FrameLoader.h"
#include "LocalFrame.h"
#include "Logging.h"
#include "ResourceLoadObserver.h"
#include "StyleProperties.h"
#include "StyleResolver.h"
#include "StyleRule.h"
#include <wtf/OrderedHashSet.h>
#include <wtf/Ref.h>
#include <wtf/SetForScope.h>
#include <wtf/text/AtomString.h>
#if USE(SUMMIT)
#include "CSSFontFamilyNameValue.h"
#include "CSSSerializationContext.h"
#include <wtf/WeakHashMap.h>
#endif

namespace WebCore {

using namespace WebKitFontFamilyNames;

#if USE(SUMMIT)
// Every web font that finishes loading bumps the font selector's version, and
// the fonts of every FontCascade are cached under that version, so each load
// gave every element new fonts: the whole document was laid out and painted
// again for each face (The Guardian loads about ten while the page builds,
// each time repainting the whole page, root layer and all). Chrome and Firefox
// lay out again only the text whose font families include the face. Here a
// load records the family it was for, and the fonts of a description whose
// families cannot reach that family are cached under the version they had, so
// those elements keep their fonts, compare equal and are left alone. Any other
// change of the font selector (rules, palettes, feature values, the font cache,
// a face's state changing without a load) is not recorded and so still renews
// all fonts. SUMMIT_FONT_LOAD_FAMILY_VERSIONS=0 renews all fonts on any load;
// SUMMIT_FONT_LOAD_TRACE=1 prints each load.
static bool fontLoadFamilyVersionsEnabledHaiku()
{
    static const bool enabled = [] {
        const char* value = getenv("SUMMIT_FONT_LOAD_FAMILY_VERSIONS");
        return !value || strcmp(value, "0");
    }();
    return enabled;
}

static const AtomString* s_modifiedFontFamilyHaiku;

// The family a face is for, as descriptions name it. CSSFontFace::family() is
// the name serialized as CSS, which quotes any name that is not all plain
// identifiers ("Font Awesome 6 Free", with the quotes: "6" is not one), so it
// never equalled a description's family and loads of such faces renewed no
// fonts: Font Awesome icons stayed invisible (drawn while the face was in its
// block period) until something else changed their style. Null when the face
// has no single family name, which records nothing and so renews all fonts.
AtomString summitFontFaceFamilyNameHaiku(const CSSFontFace& face)
{
    if (RefPtr value = dynamicDowncast<CSSFontFamilyNameValue>(face.familyCSSValue()))
        return value->fontFamilyName().value;
    return nullAtom();
}

void summitNoteModifiedFontFamilyHaiku(const AtomString* family)
{
    if (isMainThread())
        s_modifiedFontFamilyHaiku = family;
}

struct FontLoadRecordHaiku {
    unsigned version;
    AtomString family;
};

// By font selector, on the main thread: the versions that only a load of one family made.
static HashMap<unsigned, Vector<FontLoadRecordHaiku>>& fontLoadRecordsHaiku()
{
    static NeverDestroyed<HashMap<unsigned, Vector<FontLoadRecordHaiku>>> records;
    return records;
}

static bool descriptionMayUseFamilyHaiku(const CSSFontSelector& selector, const FontCascadeDescription& description, const AtomString& family)
{
    for (unsigned i = 0; i < description.familyCount(); ++i) {
        auto& candidate = description.familyAt(i);
        if (equalIgnoringASCIICase(candidate.name, family))
            return true;
        if (!candidate.isGeneric())
            continue;
        // A generic family is looked up among the faces under its own name
        // (compared above), the standard family also under the family it
        // resolves to, and the math family under a list of families.
        if (candidate.name == mathFamily.get())
            return true;
        if (candidate.name == standardFamily.get()) {
            auto resolved = FontDescription::platformResolveGenericFamily(description.script(), description.usedLocale(), candidate.name);
            if (resolved.isNull()) {
                RefPtr context = selector.scriptExecutionContext();
                if (!context)
                    return true;
                if (equalIgnoringASCIICase(context->settingsValues().fontGenericFamilies.standardFontFamily(description.script()), family))
                    return true;
            } else if (equalIgnoringASCIICase(resolved, family))
                return true;
        }
    }
    return false;
}

// A style sheet change rebuilds the style resolver, and with it every
// @font-face: buildStarted() dropped the faces no script holds, and each rule
// then made a new CSSFontFace, which "loaded" again from the memory cache and
// bumped the version once more; the build itself bumped it too. So every
// rebuild renewed the fonts of every element, and all text was laid out and
// painted again (The Guardian rebuilds its style sheets several times while
// its islands hydrate, each time with the same @font-face rules). Here the
// faces are kept through the build, a rule whose properties are what they were
// keeps its face and its loaded state, and a build that changed no face (none
// added, replaced or removed) makes a version that renews no fonts.
// SUMMIT_FONT_FACE_REUSE=0 rebuilds every face as before.
static bool fontFaceReuseEnabledHaiku()
{
    static const bool enabled = [] {
        const char* value = getenv("SUMMIT_FONT_FACE_REUSE");
        return !value || strcmp(value, "0");
    }();
    return enabled && fontLoadFamilyVersionsEnabledHaiku();
}

static bool fontLoadTraceHaiku()
{
    static const bool trace = [] {
        const char* value = getenv("SUMMIT_FONT_LOAD_TRACE");
        return value && value[0] == '1' && !value[1];
    }();
    return trace;
}

// The properties each rule's face was made from, on the main thread.
static WeakHashMap<CSSFontFace, String>& fontFaceRulePropertiesHaiku()
{
    static NeverDestroyed<WeakHashMap<CSSFontFace, String>> properties;
    return properties;
}

struct FontFaceBuildHaiku {
    unsigned startVersion { 0 };
    bool changedFaces { false };
    unsigned kept { 0 };
    unsigned made { 0 };
    unsigned removed { 0 };
    // Faces made for a rule whose text a removed face had (a new rule object
    // for the same @font-face): those still load and renew all fonts.
    HashSet<String> removedTexts;
    unsigned sameTextAsRemoved { 0 };
};

// By font selector, on the main thread, while a build of a document's selector runs.
static HashMap<unsigned, FontFaceBuildHaiku>& fontFaceBuildsHaiku()
{
    static NeverDestroyed<HashMap<unsigned, FontFaceBuildHaiku>> builds;
    return builds;
}

// A version that changed no face at all: no description's fonts depend on it.
static void recordVersionWithoutFaceChangesHaiku(unsigned selectorID, unsigned version)
{
    auto& records = fontLoadRecordsHaiku().add(selectorID, Vector<FontLoadRecordHaiku> { }).iterator->value;
    size_t index = records.size();
    while (index && records[index - 1].version > version)
        --index;
    if (index && records[index - 1].version == version)
        return;
    records.insert(index, { version, nullAtom() });
    constexpr size_t maximumRecords = 256;
    if (records.size() > maximumRecords)
        records.removeAt(0);
}

// The version under which the fonts for this description are cached: the
// newest version made by anything but a load of a family it cannot use.
unsigned summitFontSelectorVersionForDescriptionHaiku(FontSelector& selector, const FontCascadeDescription& description)
{
    unsigned version = selector.version();
    if (!fontLoadFamilyVersionsEnabledHaiku() || !isMainThread())
        return version;
    auto* cssSelector = dynamicDowncast<CSSFontSelector>(selector);
    if (!cssSelector)
        return version;
    auto iterator = fontLoadRecordsHaiku().find(cssSelector->uniqueId());
    if (iterator == fontLoadRecordsHaiku().end())
        return version;
    auto& records = iterator->value;
    size_t index = records.size();
    for (; version; --version) {
        while (index && records[index - 1].version > version)
            --index;
        if (!index || records[index - 1].version != version)
            return version;
        // A null family: a version that changed no face.
        if (!records[index - 1].family.isNull() && descriptionMayUseFamilyHaiku(*cssSelector, description, records[index - 1].family))
            return version;
    }
    return version;
}
#endif

static unsigned fontSelectorId;

Ref<CSSFontSelector> CSSFontSelector::create(ScriptExecutionContext& context)
{
    auto fontSelector = adoptRef(*new CSSFontSelector(context));
    fontSelector->suspendIfNeeded();
    return fontSelector;
}

CSSFontSelector::CSSFontSelector(ScriptExecutionContext& context)
    : ActiveDOMObject(&context)
    , m_context(context)
    , m_cssFontFaceSet(CSSFontFaceSet::create(this))
    , m_fontModifiedObserver(CSSFontFaceSet::FontModifiedObserver::create([weakThis = WeakPtr { *this }] {
        if (RefPtr protectedThis = weakThis.get())
            protectedThis->fontModified();
    }))
    , m_uniqueId(++fontSelectorId)
    , m_version(0)
{
    if (is<Document>(context)) {
        m_fontFamilyNames.reserveInitialCapacity(familyNames->size());
        for (auto& familyName : familyNames.get())
            m_fontFamilyNames.constructAndAppend(familyName);
    } else {
        m_fontFamilyNames.appendContainerWithMapping(familyNamesData.get(), [](auto& familyName) {
            return AtomString { *familyName };
        });
    }

    protect(FontCache::forCurrentThread())->addClient(*this);
    m_cssFontFaceSet->addFontModifiedObserver(m_fontModifiedObserver);
    LOG(Fonts, "CSSFontSelector %p ctor", this);
}

CSSFontSelector::~CSSFontSelector()
{
    LOG(Fonts, "CSSFontSelector %p dtor", this);

    clearFonts();

#if USE(SUMMIT)
    if (isMainThread()) {
        fontLoadRecordsHaiku().remove(m_uniqueId);
        fontFaceBuildsHaiku().remove(m_uniqueId);
    }
#endif

    if (CheckedPtr fontCache = FontCache::forCurrentThreadIfNotDestroyed())
        fontCache->removeClient(*this);
}

FontFaceSet* CSSFontSelector::fontFaceSetIfExists()
{
    return m_fontFaceSet.get();
}

FontFaceSet& CSSFontSelector::fontFaceSet()
{
    if (!m_fontFaceSet) {
        ASSERT(m_context);
        lazyInitialize(m_fontFaceSet, FontFaceSet::create(protect(*scriptExecutionContext()), m_cssFontFaceSet.get()));
    }

    return *m_fontFaceSet;
}

bool CSSFontSelector::isEmpty() const
{
    return !m_cssFontFaceSet->faceCount();
}

void CSSFontSelector::emptyCaches()
{
    m_cssFontFaceSet->emptyCaches();
}

void CSSFontSelector::buildStarted()
{
    m_buildIsUnderway = true;
#if USE(SUMMIT)
    bool reusesFaces = fontFaceReuseEnabledHaiku() && isMainThread() && is<Document>(m_context.get());
    if (!reusesFaces)
        m_cssFontFaceSet->purge();
    ++m_version;
    if (reusesFaces)
        fontFaceBuildsHaiku().set(m_uniqueId, FontFaceBuildHaiku { m_version });
#else
    m_cssFontFaceSet->purge();
    ++m_version;
#endif

    ASSERT(m_cssConnectionsPossiblyToRemove.isEmpty());
    ASSERT(m_cssConnectionsEncounteredDuringBuild.isEmpty());
    ASSERT(m_stagingArea.isEmpty());
    for (size_t i = 0; i < m_cssFontFaceSet->faceCount(); ++i) {
        Ref face = m_cssFontFaceSet.get()[i];
        if (face->cssConnection())
            m_cssConnectionsPossiblyToRemove.add(WTF::move(face));
    }

    m_paletteMap.clear();
}

void CSSFontSelector::buildCompleted()
{
    if (!m_buildIsUnderway)
        return;

    m_buildIsUnderway = false;

#if USE(SUMMIT)
    FontFaceBuildHaiku* build = nullptr;
    if (isMainThread()) {
        auto iterator = fontFaceBuildsHaiku().find(m_uniqueId);
        if (iterator != fontFaceBuildsHaiku().end())
            build = &iterator->value;
    }
#endif
    // Some font faces weren't re-added during the build process.
    for (auto& face : m_cssConnectionsPossiblyToRemove) {
        RefPtr connection = face->cssConnection();
        ASSERT(connection);
        if (!m_cssConnectionsEncounteredDuringBuild.contains(*connection)) {
#if USE(SUMMIT)
            if (build) {
                build->changedFaces = true;
                build->removed++;
                if (fontLoadTraceHaiku()) {
                    auto iterator = fontFaceRulePropertiesHaiku().find(face.get());
                    if (iterator != fontFaceRulePropertiesHaiku().end())
                        build->removedTexts.add(iterator->value);
                }
            }
#endif
            m_cssFontFaceSet->remove(face);
        }
    }

    for (auto& item : m_stagingArea)
        addFontFaceRule(item.styleRuleFontFace, item.isInitiatingElementInUserAgentShadowTree);
    m_cssConnectionsEncounteredDuringBuild.clear();
    m_stagingArea.clear();
    m_cssConnectionsPossiblyToRemove.clear();
#if USE(SUMMIT)
    if (isMainThread()) {
        auto finished = fontFaceBuildsHaiku().take(m_uniqueId);
        if (finished.startVersion) {
            if (!finished.changedFaces)
                recordVersionWithoutFaceChangesHaiku(m_uniqueId, finished.startVersion);
            if (fontLoadTraceHaiku())
                fprintf(stderr, "Summit font faces rebuilt: %u kept, %u made (%u as a removed one), %u removed (version %u %s)\n", finished.kept, finished.made,
                    finished.sameTextAsRemoved, finished.removed, finished.startVersion, finished.changedFaces ? "renews fonts" : "renews none");
        }
    }
#endif
}

void CSSFontSelector::addFontFaceRule(StyleRuleFontFace& fontFaceRule, bool isInitiatingElementInUserAgentShadowTree)
{
    if (m_buildIsUnderway) {
        m_cssConnectionsEncounteredDuringBuild.add(fontFaceRule);
        m_stagingArea.append({fontFaceRule, isInitiatingElementInUserAgentShadowTree});
        return;
    }

    Ref style = fontFaceRule.properties();
    RefPtr fontFamily = style->getPropertyCSSValue(CSSPropertyID::FontFamily);
    RefPtr fontStyle = style->getPropertyCSSValue(CSSPropertyID::FontStyle);
    RefPtr fontWeight = style->getPropertyCSSValue(CSSPropertyID::FontWeight);
    RefPtr fontWidth = style->getPropertyCSSValue(CSSPropertyID::FontWidth);
    RefPtr srcList = dynamicDowncast<CSSValueList>(style->getPropertyCSSValue(CSSPropertyID::Src));
    RefPtr unicodeRange = style->getPropertyCSSValue(CSSPropertyID::UnicodeRange);
    RefPtr rangeList = downcast<CSSValueList>(unicodeRange.get());
    RefPtr featureSettings = style->getPropertyCSSValue(CSSPropertyID::FontFeatureSettings);
    RefPtr display = style->getPropertyCSSValue(CSSPropertyID::FontDisplay);
    RefPtr ascentOverride = style->getPropertyCSSValue(CSSPropertyID::AscentOverride);
    RefPtr descentOverride = style->getPropertyCSSValue(CSSPropertyID::DescentOverride);
    RefPtr lineGapOverride = style->getPropertyCSSValue(CSSPropertyID::LineGapOverride);
    RefPtr sizeAdjust = style->getPropertyCSSValue(CSSPropertyID::SizeAdjust);
    if (!fontFamily || !srcList || (unicodeRange && !rangeList))
        return;

    if (!srcList->length())
        return;

#if USE(SUMMIT)
    bool tracksFaces = fontFaceReuseEnabledHaiku() && isMainThread() && is<Document>(m_context.get());
    String propertiesText = tracksFaces ? style->asText(CSS::defaultSerializationContext()) : String();
    auto buildIterator = tracksFaces ? fontFaceBuildsHaiku().find(m_uniqueId) : fontFaceBuildsHaiku().end();
    auto* build = tracksFaces && buildIterator != fontFaceBuildsHaiku().end() ? &buildIterator->value : nullptr;
    if (tracksFaces) {
        // The same rule, unchanged: its face (and what it loaded) stays.
        if (RefPtr existingFace = m_cssFontFaceSet->lookUpByCSSConnection(fontFaceRule)) {
            auto iterator = fontFaceRulePropertiesHaiku().find(*existingFace);
            if (iterator != fontFaceRulePropertiesHaiku().end() && iterator->value == propertiesText) {
                if (build)
                    build->kept++;
                return;
            }
        }
        if (build) {
            build->changedFaces = true;
            build->made++;
            if (build->removedTexts.contains(propertiesText))
                build->sameTextAsRemoved++;
        }
    }
#endif

    SetForScope creatingFont(m_creatingFont, true);
    auto fontFace = CSSFontFace::create(*this, &fontFaceRule);
#if USE(SUMMIT)
    if (tracksFaces)
        fontFaceRulePropertiesHaiku().set(fontFace.get(), WTF::move(propertiesText));
#endif

    fontFace->setFamily(*fontFamily);
    if (fontStyle)
        fontFace->setStyle(*fontStyle);
    if (fontWeight)
        fontFace->setWeight(*fontWeight);
    if (fontWidth)
        fontFace->setWidth(*fontWidth);
    if (rangeList)
        fontFace->setUnicodeRange(*rangeList);
    if (featureSettings)
        fontFace->setFeatureSettings(*featureSettings);
    if (display)
        fontFace->setDisplay(*display);
    if (ascentOverride)
        fontFace->setAscentOverride(*ascentOverride);
    if (descentOverride)
        fontFace->setDescentOverride(*descentOverride);
    if (lineGapOverride)
        fontFace->setLineGapOverride(*lineGapOverride);
    if (sizeAdjust)
        fontFace->setSizeAdjust(*sizeAdjust);

    CSSFontFace::appendSources(fontFace, *srcList, protect(scriptExecutionContext()), isInitiatingElementInUserAgentShadowTree);

    if (RefPtr<CSSFontFace> existingFace = m_cssFontFaceSet->lookUpByCSSConnection(fontFaceRule)) {
        // This adoption is fairly subtle. Script can trigger a purge of m_cssFontFaceSet at any time,
        // which will cause us to just rely on the memory cache to retain the bytes of the file the next
        // time we build up the CSSFontFaceSet. However, when the CSS Font Loading API is involved,
        // the FontFace and FontFaceSet objects need to retain state. We create the new CSSFontFace object
        // while the old one is still in scope so that the memory cache will be forced to retain the bytes
        // of the resource. This means that the CachedFont will temporarily have two clients (until the
        // old CSSFontFace goes out of scope, which should happen at the end of this "if" block). Because
        // the CSSFontFaceSource objects will inspect their CachedFonts, the new CSSFontFace is smart enough
        // to enter the correct state() during the next pump(). This approach of making a new CSSFontFace is
        // simpler than computing and applying a diff of the StyleProperties.
        m_cssFontFaceSet->remove(*existingFace);
        if (RefPtr existingWrapper = existingFace->existingWrapper())
            existingWrapper->adopt(fontFace.get());
    }

    m_cssFontFaceSet->add(fontFace.get());
    ++m_version;
}

void CSSFontSelector::addFontPaletteValuesRule(const StyleRuleFontPaletteValues& fontPaletteValuesRule)
{

    auto& name = fontPaletteValuesRule.name();
    ASSERT(!name.isNull());

    auto& fontFamilies = fontPaletteValuesRule.fontFamilies();
    if (fontFamilies.isEmpty())
        return;

    for (auto& fontFamily : fontFamilies)
        m_paletteMap.set(std::make_pair(fontFamily, name), fontPaletteValuesRule.customPalette());

    ++m_version;
}

void CSSFontSelector::addFontFeatureValuesRule(const StyleRuleFontFeatureValues& fontFeatureValuesRule)
{
    Ref<FontFeatureValues> fontFeatureValues = fontFeatureValuesRule.value();

    for (const auto& fontFamily : fontFeatureValuesRule.fontFamilies()) {
        // https://www.w3.org/TR/css-fonts-3/#font-family-casing
        auto lowercased = fontFamily.string().convertToLowercaseWithoutLocale();
        if (RefPtr exist = m_featureValues.get(lowercased))
            exist->updateOrInsert(fontFeatureValues.get());
        else
            m_featureValues.set(lowercased, fontFeatureValues);
    }

    ++m_version;
}

void CSSFontSelector::registerForInvalidationCallbacks(FontSelectorClient& client)
{
    m_clients.add(&client);
}

void CSSFontSelector::unregisterForInvalidationCallbacks(FontSelectorClient& client)
{
    m_clients.remove(&client);
}

void CSSFontSelector::dispatchInvalidationCallbacks()
{
    ++m_version;

    for (auto& client : copyToVector(m_clients)) {
        if (m_clients.contains(client))
            client->fontsNeedUpdate(*this);
    }
}

void CSSFontSelector::opportunisticallyStartFontDataURLLoading(const FontCascadeDescription& description, const AtomString& familyName)
{
    RefPtr segmentedFontFace = m_cssFontFaceSet->fontFace(description.fontSelectionRequest(), description.variantCaps(), familyName);
    if (!segmentedFontFace)
        return;

    RefPtr context = m_context.get();
    if (!context)
        return;

    auto trustedType = context->settingsValues().downloadableBinaryFontTrustedTypes;

    for (Ref face : segmentedFontFace->constituentFaces())
        face->opportunisticallyStartFontDataURLLoading(trustedType);
}

#if USE(SUMMIT)
// The next version (dispatchInvalidationCallbacks() makes it) changes only the faces of this family.
static void recordFamilyVersionHaiku(const ScriptExecutionContext* context, unsigned selectorID, unsigned version, const AtomString& family, ASCIILiteral what)
{
    if (!fontLoadFamilyVersionsEnabledHaiku() || !isMainThread() || !is<Document>(context))
        return;
    static const bool trace = [] {
        const char* value = getenv("SUMMIT_FONT_LOAD_TRACE");
        return value && value[0] == '1' && !value[1];
    }();
    if (trace)
        fprintf(stderr, "Summit font %s: '%s' (version %u)\n", what.characters(), makeUTF8CString(family.string()).data(), version);
    if (family.isEmpty())
        return;
    auto& records = fontLoadRecordsHaiku().add(selectorID, Vector<FontLoadRecordHaiku> { }).iterator->value;
    constexpr size_t maximumRecords = 256;
    if (records.size() >= maximumRecords)
        records.removeAt(0);
    records.append({ version, family });
}
#endif

void CSSFontSelector::fontLoaded(CSSFontFace& face)
{
#if USE(SUMMIT)
    recordFamilyVersionHaiku(m_context.get(), m_uniqueId, m_version + 1, summitFontFaceFamilyNameHaiku(face), "load"_s);
#else
    UNUSED_PARAM(face);
#endif
    dispatchInvalidationCallbacks();
}

void CSSFontSelector::fontModified()
{
    if (!m_creatingFont && !m_buildIsUnderway) {
#if USE(SUMMIT)
        // A face was added or removed (FontFaceSet.add(), delete()).
        if (s_modifiedFontFamilyHaiku)
            recordFamilyVersionHaiku(m_context.get(), m_uniqueId, m_version + 1, *s_modifiedFontFamilyHaiku, "face added or removed"_s);
#endif
        dispatchInvalidationCallbacks();
    }
}

void CSSFontSelector::updateStyleIfNeeded()
{
    if (RefPtr document = dynamicDowncast<Document>(m_context.get()))
        document->updateStyleIfNeeded();
}

void CSSFontSelector::updateStyleIfNeeded(CSSFontFace&)
{
    updateStyleIfNeeded();
}

void CSSFontSelector::fontCacheInvalidated()
{
    dispatchInvalidationCallbacks();
}

std::optional<AtomString> CSSFontSelector::resolveGenericFamily(const FontDescription& fontDescription, const AtomString& familyName)
{
    auto platformResult = FontDescription::platformResolveGenericFamily(fontDescription.script(), fontDescription.usedLocale(), familyName);
    if (!platformResult.isNull())
        return platformResult;

    if (!m_context)
        return std::nullopt;

    const auto& settings = protect(scriptExecutionContext())->settingsValues();

    UScriptCode script = fontDescription.script();
    auto familyNameIndex = m_fontFamilyNames.find(familyName);
    if (familyNameIndex != notFound) {
        if (auto familyString = settings.fontGenericFamilies.fontFamily(static_cast<FamilyNamesIndex>(familyNameIndex), script))
            return AtomString(*familyString);
    }

    return std::nullopt;
}

FontPaletteValues CSSFontSelector::lookupFontPaletteValues(const AtomString& familyName, const FontDescription& fontDescription) const
{
    Vector<FontPaletteValues::CustomPalette> customPalettes;
    for (auto& paletteName : fontDescription.fontPalette().referencedIdentifiers()) {
        auto iterator = m_paletteMap.find(std::make_pair(familyName, paletteName));
        if (iterator == m_paletteMap.end())
            continue;
        auto& customPalette = iterator->value;
        if (customPalette.basePalette || !customPalette.overrideColors.isEmpty())
            customPalettes.append(customPalette);
    }
    return FontPaletteValues { WTF::move(customPalettes) };
}

RefPtr<FontFeatureValues> CSSFontSelector::lookupFontFeatureValues(const AtomString& familyName) const
{
    // https://www.w3.org/TR/css-fonts-3/#font-family-casing
    auto lowercased = familyName.string().convertToLowercaseWithoutLocale();
    auto iterator = m_featureValues.find(lowercased);
    if (iterator == m_featureValues.end())
        return nullptr;

    return iterator->value.ptr();
}

// Fonts with appropriate Unicode coverage and OpenType features are required for good math
// rendering. These requirements as well as the up-to-date list of known math fonts to fulfill
// these requirements are listed on http://trac.webkit.org/wiki/MathML/Fonts.
using MathFontList = std::array<AtomString, 19>;
static const MathFontList& mathFontList()
{
    static const NeverDestroyed list = MathFontList {
        // This font has Computer Modern style and is provided with most TeX & Linux distributions.
        // We put it as the default because its style is familiar to TeX, Wikipedia and math people.
        "Latin Modern Math"_s,
        // The following fonts have Times style and are provided with most TeX & Linux distributions.
        // We put XITS & STIX as a second option because they have very good unicode coverage.
        // STIX Two is a complete redesign of STIX that fixes serious bugs in version one so we put it in first position.
        // XITS is a fork of STIX with bug fixes and more Arabic/RTL features so we put it in second position.
        "STIX Two Math"_s,
        "XITS Math"_s,
        "STIX Math"_s,
        "Libertinus Math"_s,
        "TeX Gyre Termes Math"_s,
        // These fonts respectively have style compatible with Bookman Old and Century Schoolbook.
        // They are provided with most TeX & Linux distributions.
        "TeX Gyre Bonum Math"_s,
        "TeX Gyre Schola"_s,
        // DejaVu is pre-installed on many Linux distributions and is included in LibreOffice.
        "DejaVu Math TeX Gyre"_s,
        // The following fonts have Palatino style and are provided with most TeX & Linux distributions.
        // Asana Math has some rendering issues (e.g. missing italic correction) so we put it after.
        "TeX Gyre Pagella Math"_s,
        "Asana Math"_s,
        // The following fonts are proprietary and have not much been tested so we put them at the end.
        // Cambria Math it is pre-installed on Windows 7 and higher.
        "Cambria Math"_s,
        "Lucida Bright Math"_s,
        "Minion Math"_s,
        // The following fonts do not satisfy the requirements for good mathematical rendering.
        // These are pre-installed on Mac and iOS so we list them to provide minimal unicode-based
        // mathematical rendering. For more explanation of fallback mechanisms and missing features see
        // http://trac.webkit.org/wiki/MathML/Fonts#ObsoleteFontsandFallbackMechanisms.
        // STIX fonts have best unicode coverage so we put them first.
        "STIXGeneral"_s,
        "STIXSizeOneSym"_s,
        "Symbol"_s,
        "Times New Roman"_s,
        // Mathematical fonts generally use "serif" style. Hence we append the generic "serif" family
        // as a fallback in order to increase our chance to find a mathematical font.
        "serif"_s,
    };
    return list;
}

FontRanges CSSFontSelector::fontRangesForFamily(const FontDescription& fontDescription, const FontFamily& fontFamily)
{
    // If this ASSERT() fires, it usually means you forgot a document.updateStyleIfNeeded() somewhere.
    ASSERT(!m_buildIsUnderway);

    const auto& familyName = fontFamily.name;

    // FIXME: The spec (and Firefox) says user specified generic families (sans-serif etc.) should be resolved before the @font-face lookup too.
    bool resolveGenericFamilyFirst = familyName == m_fontFamilyNames.at(FamilyNamesIndex::StandardFamily);

    AtomString familyForLookup = familyName;
    auto isGenericFontFamily = IsGenericFontFamily::No;
    const FontDescription* fontDescriptionForLookup = &fontDescription;
    auto resolveAndAssignGenericFamily = [&] {
        if (!fontFamily.isGeneric())
            return;
        if (auto genericFamilyOptional = resolveGenericFamily(fontDescription, familyName)) {
            familyForLookup = *genericFamilyOptional;
            isGenericFontFamily = IsGenericFontFamily::Yes;
        }
    };

    auto fontPaletteValues = lookupFontPaletteValues(familyName, fontDescription);
    auto fontFeatureValues = lookupFontFeatureValues(familyName);

    // Handle the generic math font family a bit differently.
    if (fontFamily.isGeneric() && familyName == m_fontFamilyNames.at(FamilyNamesIndex::MathFamily)) {
        // First check if the user has defined a preference.
        const auto& settings = protect(scriptExecutionContext())->settingsValues();
        const String& preferredMathFamily = settings.fontGenericFamilies.mathFontFamily(fontDescription.script());
        if (!preferredMathFamily.isEmpty() && familyName != preferredMathFamily) {
            auto ranges = fontRangesForFamily(fontDescription, FontFamily { AtomString(preferredMathFamily), FontFamilyKind::Specified });
            if (!ranges.isNull())
                return { WTF::move(ranges), IsGenericFontFamily::Yes };
        }

        // Otherwise, iterate through the font list to find a valid fallback.
        for (auto& family : mathFontList()) {
            auto ranges = fontRangesForFamily(fontDescription, FontFamily { family, FontFamilyKind::Specified });
            if (!ranges.isNull())
                return { WTF::move(ranges), IsGenericFontFamily::Yes };
        }
    }

    if (resolveGenericFamilyFirst)
        resolveAndAssignGenericFamily();
    RefPtr document = dynamicDowncast<Document>(m_context.get());
    if (RefPtr face = m_cssFontFaceSet->fontFace(fontDescriptionForLookup->fontSelectionRequest(), fontDescriptionForLookup->variantCaps(), familyForLookup)) {
        if (document && document->settings().webAPIStatisticsEnabled())
            ResourceLoadObserver::singleton().logFontLoad(*document, familyForLookup.string(), true);
        return { face->fontRanges(*fontDescriptionForLookup, fontPaletteValues, fontFeatureValues), isGenericFontFamily };
    }

    if (!resolveGenericFamilyFirst)
        resolveAndAssignGenericFamily();

    auto font = protect(FontCache::forCurrentThread())->fontForFamily(*fontDescriptionForLookup, familyForLookup, { { }, { }, fontPaletteValues, fontFeatureValues, 1.0 });
    if (document && document->settings().webAPIStatisticsEnabled())
        ResourceLoadObserver::singleton().logFontLoad(*document, familyForLookup.string(), !!font);
    return { FontRanges { WTF::move(font) }, isGenericFontFamily };
}

void CSSFontSelector::clearFonts()
{
    m_isStopped = true;
    m_cssFontFaceSet->clear();
    m_clients.clear();
}

size_t CSSFontSelector::fallbackFontCount()
{
    if (m_isStopped)
        return 0;

    return protect(scriptExecutionContext())->settingsValues().fontFallbackPrefersPictographs ? 1 : 0;
}

RefPtr<Font> CSSFontSelector::fallbackFontAt(const FontDescription& fontDescription, size_t index)
{
    ASSERT_UNUSED(index, !index);

    if (m_isStopped)
        return nullptr;

    RefPtr context = m_context.get();
    if (!context->settingsValues().fontFallbackPrefersPictographs)
        return nullptr;
    auto& pictographFontFamily = context->settingsValues().fontGenericFamilies.pictographFontFamily();
    RefPtr font = protect(FontCache::forCurrentThread())->fontForFamily(fontDescription, pictographFontFamily);
    if (RefPtr document = dynamicDowncast<Document>(context.get()); document && document->settingsValues().webAPIStatisticsEnabled)
        ResourceLoadObserver::singleton().logFontLoad(*document, pictographFontFamily, !!font);

    return font;
}

bool CSSFontSelector::isSimpleFontSelectorForDescription() const
{
    // font face rules still pending
    if (m_stagingArea.size())
        return false;

    // FIXME: remove this when we fix counter style rules mutation.
    if (auto* document = dynamicDowncast<Document>(m_context.get())) {
        if (document->counterStyleRegistry().hasAuthorCounterStyles())
            return false;
    }

    return !m_cssFontFaceSet->faceCount() && m_featureValues.isEmpty() && m_paletteMap.isEmpty();
}

}
