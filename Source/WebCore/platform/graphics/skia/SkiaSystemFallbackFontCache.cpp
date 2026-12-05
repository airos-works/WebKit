/*
 * Copyright (C) 2025 Igalia S.L.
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
#include "SkiaSystemFallbackFontCache.h"

#if USE(SKIA) && !OS(ANDROID) && !PLATFORM(WIN)
#include "FontCache.h"
#include <fontconfig/fontconfig.h>
#include <wtf/FileSystem.h>
#include <wtf/HashTraits.h>
#include <wtf/Lock.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/Hasher.h>
#include <wtf/text/CharacterProperties.h>
#include <wtf/text/MakeString.h>

namespace WebCore {

static String filePathFromPattern(FcPattern* pattern)
{
    FcChar8* filename = nullptr;
    if (FcPatternGetString(pattern, FC_FILE, 0, &filename) != FcResultMatch || !filename)
        return { };

    const char* sysroot = reinterpret_cast<const char*>(FcConfigGetSysRoot(nullptr));
    if (!sysroot)
        return String::fromUTF8(reinterpret_cast<const char*>(filename));

    return FileSystem::pathByAppendingComponent(String::fromUTF8(sysroot), String::fromUTF8(reinterpret_cast<const char*>(filename)));
}

#if USE(SUMMIT)
// Whether a font file fontconfig lists is there, asked once per file: a set
// of fallback fonts is made for every locale a page uses, and Wikipedia's
// links to its other languages (about 200 lang attributes) checked every
// system font file again for each, 11 % of the main thread while it loaded.
static bool fontFileExistsHaiku(const String& path)
{
    static Lock lock;
    static NeverDestroyed<HashMap<String, bool>> known;
    Locker locker { lock };
    return known->ensure(path, [&] { return FileSystem::fileExists(path); }).iterator->value;
}
#endif

class FontSetCache {
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(FontSetCache);
    WTF_MAKE_NONCOPYABLE(FontSetCache);
    class FontSet;
public:
    FontSetCache(UniqueRef<FontSet>&& fontSet)
        : m_fontSet(WTF::move(fontSet))
    {
    }
    ~FontSetCache() = default;

    static std::unique_ptr<FontSetCache> create(const String& locale)
    {
        auto fontSet = FontSet::create(locale);
        if (!fontSet)
            return nullptr;
        return makeUnique<FontSetCache>(makeUniqueRefFromNonNullUniquePtr(WTF::move(fontSet)));
    }

    struct Font {
        Font(String&& path, int ttcIndex, FcCharSet* charSet, bool color)
            : path(WTF::move(path))
            , ttcIndex(ttcIndex)
            , charSet(charSet)
            , color(color)
        {
        }

        String path;
        int ttcIndex { 0 };
        FcCharSet* charSet { nullptr }; // Owned by FcFontSet.
        bool color { false };
    };

    const FontSetCache::Font* fontForCharacterCluster(FcCharSet* charSet, bool preferColor)
    {
        return m_fontSet->bestForCharacterCluster(charSet, preferColor);
    }

private:
    class FontSet {
        WTF_DEPRECATED_MAKE_FAST_ALLOCATED(FontSet);
    public:
        static std::unique_ptr<FontSet> create(const String& locale)
        {
            auto* pattern = FcPatternCreate();
            if (!locale.isNull()) {
                FcLangSet* langSet = FcLangSetCreate();
                FcLangSetAdd(langSet, reinterpret_cast<const FcChar8*>(makeUTF8CString(locale).legacyCStringPointer()));
                FcPatternAddLangSet(pattern, FC_LANG, langSet);
                FcLangSetDestroy(langSet);
            }

            FcPatternAddBool(pattern, FC_SCALABLE, FcTrue);

            FcConfigSubstitute(nullptr, pattern, FcMatchPattern);
            FcDefaultSubstitute(pattern);

            FcResult result;
            FcFontSet* fontSet = FcFontSort(nullptr, pattern, FcFalse, nullptr, &result);
            FcPatternDestroy(pattern);

            if (!fontSet)
                return nullptr;

            return makeUnique<FontSet>(fontSet);
        }

        FontSet(FcFontSet* fontSet)
            : m_fontSet(fontSet)
        {
            for (int i = 0; i < m_fontSet->nfont; ++i) {
                IGNORE_CLANG_WARNINGS_BEGIN("unsafe-buffer-usage")
                FcPattern* pattern = m_fontSet->fonts[i];
                IGNORE_CLANG_WARNINGS_END
                if (!pattern)
                    continue;

                FcCharSet* charSet = nullptr;
                if (FcPatternGetCharSet(pattern, FC_CHARSET, 0, &charSet) != FcResultMatch)
                    continue;

                auto filepath = filePathFromPattern(pattern);
#if USE(SUMMIT)
                if (filepath.isEmpty() || !fontFileExistsHaiku(filepath))
                    continue;
#else
                if (filepath.isEmpty() || !FileSystem::fileExists(filepath))
                    continue;
#endif

                int ttcIndex;
                if (FcPatternGetInteger(pattern, FC_INDEX, 0, &ttcIndex) != FcResultMatch)
                    ttcIndex = 0;

                FcBool color = FcFalse;
#ifdef FC_COLOR
                FcPatternGetBool(pattern, FC_COLOR, 0, &color);
#endif
                m_fallbackList.append(Font(WTF::move(filepath), ttcIndex, charSet, color));
            }
        }

        ~FontSet()
        {
            FcFontSetDestroy(m_fontSet);
        }

        const FontSetCache::Font* bestForCharacterCluster(FcCharSet* charSet, bool preferColor)
        {
            if (m_fallbackList.isEmpty())
                return nullptr;

            const FontSetCache::Font* bestFont = nullptr;
            int minScore = std::numeric_limits<int>::max();
            for (const auto& font : m_fallbackList) {
                int score = FcCharSetSubtractCount(charSet, font.charSet);
                if (!score && preferColor && !font.color) {
                    // A monochrome emoji font (Noto Emoji) can sort ahead of
                    // the color one; take it only if no color font covers the
                    // cluster (#131).
                    if (!bestFont || minScore) {
                        bestFont = &font;
                        minScore = 0;
                    }
                    continue;
                }
                if (!score) {
                    bestFont = &font;
                    break;
                }

                if (score < minScore) {
                    bestFont = &font;
                    minScore = score;
                }
            }

            return bestFont;
        }

    private:
        FcFontSet* m_fontSet { nullptr };
        Vector<FontSetCache::Font> m_fallbackList;

    };
    const UniqueRef<FontSet> m_fontSet;
};

SkiaSystemFallbackFontCache::SkiaSystemFallbackFontCache() = default;

SkiaSystemFallbackFontCache::~SkiaSystemFallbackFontCache() = default;

sk_sp<SkTypeface> SkiaSystemFallbackFontCache::fontForCharacterCluster(const String& locale, StringView stringView)
{
#if USE(SUMMIT)
    static const bool clusterCache = !getenv("SUMMIT_FALLBACK_CLUSTER_CACHE") || strcmp(getenv("SUMMIT_FALLBACK_CLUSTER_CACHE"), "0");
    String clusterKey;
    if (clusterCache) {
        clusterKey = makeString(locale.isNull() ? emptyString() : locale, '\x1f', stringView);
        if (auto it = m_clusterCacheHaiku.find(clusterKey); it != m_clusterCacheHaiku.end())
            return it->value;
        // Pages with many scripts stay well below this; a runaway one does
        // not grow it for ever.
        if (m_clusterCacheHaiku.size() >= 8192)
            m_clusterCacheHaiku.clear();
    }
    auto remember = [&](sk_sp<SkTypeface> typeface) {
        if (clusterCache)
            m_clusterCacheHaiku.set(clusterKey, typeface);
        return typeface;
    };
#else
    auto remember = [](sk_sp<SkTypeface> typeface) { return typeface; };
#endif
    FcCharSet* charSet = FcCharSetCreate();
    bool hasNonIgnorableCharacters = false;
    // Emoji presentation (the emoji locale, U+FE0F, or a character shown as
    // emoji by default) asks for a color font; U+FE0E asks for text.
    bool preferColor = locale == "und-Zsye"_s;
    bool requireText = false;
    for (char32_t character : stringView.codePoints()) {
        if (character == 0xFE0F || isEmojiWithPresentationByDefault(character))
            preferColor = true;
        else if (character == 0xFE0E)
            requireText = true;
        if (!isDefaultIgnorableCodePoint(character)) {
            FcCharSetAddChar(charSet, character);
            hasNonIgnorableCharacters = true;
        }
    }

    if (!hasNonIgnorableCharacters) {
        FcCharSetDestroy(charSet);
        return remember(nullptr);
    }

    auto& fontSetCache = m_cache.ensure(locale.isNull() ? emptyString() : locale, [&] {
        return FontSetCache::create(locale);
    }).iterator->value;

    if (!fontSetCache)
        return nullptr;

    const auto* font = fontSetCache->fontForCharacterCluster(charSet, preferColor && !requireText);
    FcCharSetDestroy(charSet);
    if (!font)
        return remember(nullptr);
#if USE(SUMMIT)
    if (getenv("SUMMIT_FALLBACK_TRACE"))
        fprintf(stderr, "Summit fonts: fallback for U+%04X (%u code units, %s%s) -> %s #%d\n", unsigned(*stringView.codePoints().begin()), stringView.length(), makeUTF8CString(locale).legacyCStringPointer(), preferColor && !requireText ? ", color" : "", makeUTF8CString(font->path).legacyCStringPointer(), font->ttcIndex);
#endif

    return remember(m_typefaceCache.ensure({ font->path, font->ttcIndex }, [font] -> sk_sp<SkTypeface> {
        return FontCache::forCurrentThread().fontManager().makeFromFile(makeUTF8CString(font->path).legacyCStringPointer(), font->ttcIndex);
    }).iterator->value);
}

void SkiaSystemFallbackFontCache::clear()
{
    m_cache.clear();
    m_typefaceCache.clear();
#if USE(SUMMIT)
    m_clusterCacheHaiku.clear();
#endif
}

} // namepsace WebCore

#endif // USE(SKIA) && !OS(ANDROID) && !PLATFORM(WIN)
