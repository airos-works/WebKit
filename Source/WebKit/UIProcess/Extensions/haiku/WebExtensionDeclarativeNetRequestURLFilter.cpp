/*
 * Copyright (C) 2026 KunanyiOS contributors.
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "config.h"
#include "WebExtensionDeclarativeNetRequestURLFilter.h"

#if ENABLE(WK_WEB_EXTENSIONS) && ENABLE(CONTENT_EXTENSIONS)

#include <WebCore/CombinedURLFilters.h>
#include <WebCore/URLFilterParser.h>
#include <functional>
#include <wtf/ASCIICType.h>
#include <wtf/text/MakeString.h>
#include <wtf/text/StringBuilder.h>
#include <wtf/ListHashSet.h>
#include <wtf/text/StringToIntegerConversion.h>

namespace WebKit {

// WebCore's filter compiler has no alternation, no counted repetition and no
// \d, \w or \s, but a filter may have several patterns (a union). Rewrites a
// regexFilter into patterns it accepts, matching the same URLs:
// - each '|' becomes whole patterns: "^a(?:$|\?)" gives "^a$" and "^a\?".
//   Capturing groups stay; non-capturing ones are inlined, since "(?:$)" is
//   rejected as a misplaced end of line;
// - "x{m,n}" becomes m copies of x and n - m of "x?" ("x{m,}": then "x*");
// - a quantified group of alternatives becomes a character class when each
//   alternative is one character or class ("(a|[0-9])+": "[a0-9]+"), else
//   the union of its expansions for "?" and finite counts ("(ab|c)?": "", "ab"
//   and "c"); "*", "+" and "{m,}" over longer alternatives cannot be written
//   for WebCore (Unsupported);
// - \d, \w, \s and their negations become classes.
// Too many patterns, counts above maximumRepetition or a pattern above
// maximumPatternLength are TooLarge (Chrome: memoryLimitExceeded). Group
// numbers may change; only the patterns use the result.
enum class RegexRewriteFailure : uint8_t { Unsupported, TooLarge };

static std::expected<Vector<String>, RegexRewriteFailure> rewriteRegexForContentRules(StringView expression, size_t maximumCount)
{
    constexpr unsigned maximumRepetition = 64;
    constexpr size_t maximumPatternLength = 8 * 1024;
    std::optional<RegexRewriteFailure> failure;
    auto fail = [&](RegexRewriteFailure reason) -> std::nullopt_t {
        if (!failure)
            failure = reason;
        return std::nullopt;
    };
    size_t position = 0;
    // A counted quantifier at position: {m}, {m,} or {m,n} (nullopt: none).
    // Anything else, such as a lone '{', is a literal, as in JavaScript.
    auto countedQuantifier = [&]() -> std::optional<std::pair<unsigned, std::optional<unsigned>>> {
        if (position >= expression.length() || expression[position] != '{')
            return std::nullopt;
        size_t end = expression.find('}', position);
        if (end == notFound)
            return std::nullopt;
        auto body = expression.substring(position + 1, end - position - 1);
        size_t comma = body.find(',');
        auto minimum = parseInteger<unsigned>(comma == notFound ? body : body.left(comma));
        if (!minimum)
            return std::nullopt;
        std::optional<unsigned> maximum = *minimum;
        if (comma != notFound) {
            auto rest = body.substring(comma + 1);
            if (rest.isEmpty())
                maximum = std::nullopt;
            else if (!(maximum = parseInteger<unsigned>(rest)) || *maximum < *minimum)
                return std::nullopt;
        }
        position = end + 1;
        if (position < expression.length() && expression[position] == '?')
            ++position; // lazy: the same URLs match
        return std::pair { *minimum, maximum };
    };
    auto repeat = [&](StringView atom, unsigned minimum, std::optional<unsigned> maximum) -> std::optional<String> {
        if (minimum > maximumRepetition || (maximum && *maximum > maximumRepetition))
            return fail(RegexRewriteFailure::TooLarge);
        StringBuilder builder;
        for (unsigned i = 0; i < minimum; ++i)
            builder.append(atom);
        if (!maximum)
            builder.append(atom, '*');
        else {
            for (unsigned i = minimum; i < *maximum; ++i)
                builder.append(atom, '?');
        }
        return builder.toString();
    };
    // \d, \w and \s (and, outside a class, their negations) as classes.
    auto builtInClass = [](char16_t character, bool inClass) -> std::optional<ASCIILiteral> {
        switch (character) {
        case 'd': return inClass ? "0-9"_s : "[0-9]"_s;
        case 'w': return inClass ? "A-Za-z0-9_"_s : "[A-Za-z0-9_]"_s;
        case 's': return inClass ? " \\t\\n\\r\\f\\v"_s : "[ \\t\\n\\r\\f\\v]"_s;
        case 'D': return inClass ? std::nullopt : std::optional { "[^0-9]"_s };
        case 'W': return inClass ? std::nullopt : std::optional { "[^A-Za-z0-9_]"_s };
        case 'S': return inClass ? std::nullopt : std::optional { "[^ \\t\\n\\r\\f\\v]"_s };
        default: return std::nullopt;
        }
    };
    // One alternative as a class member, if it is one character or a
    // non-negated class; "." stands for any character.
    auto classMember = [](const String& option) -> std::optional<String> {
        if (option.length() == 1 && !StringView("^$|()[]{}?*+\\"_s).contains(option[0])) {
            if (option[0] == '.')
                return String("."_s);
            if (isASCIIAlphanumeric(option[0]))
                return option;
            return makeString('\\', option[0]);
        }
        if (option.length() == 2 && option[0] == '\\' && !isASCIIAlphanumeric(option[1]))
            return option;
        if (option.length() >= 3 && option[0] == '[' && option[1] != '^' && option[option.length() - 1] == ']') {
            // Only one class: no unescaped ']' before the last character.
            for (size_t index = 1; index + 1 < option.length(); ++index) {
                if (option[index] == '\\')
                    ++index;
                else if (option[index] == ']')
                    return std::nullopt;
            }
            return option.substring(1, option.length() - 2);
        }
        return std::nullopt;
    };
    auto asClass = [&](const Vector<String>& options) -> std::optional<String> {
        StringBuilder members;
        for (auto& option : options) {
            auto member = classMember(option);
            if (!member)
                return std::nullopt;
            if (*member == "."_s)
                return String("."_s);
            members.append(*member);
        }
        return makeString('[', members.toString(), ']');
    };
    // All concatenations of one of each list, within maximumCount.
    auto product = [&](const Vector<String>& prefixes, const Vector<String>& suffixes) -> std::optional<Vector<String>> {
        Vector<String> combined;
        for (auto& prefix : prefixes) {
            for (auto& suffix : suffixes) {
                combined.append(makeString(prefix, suffix));
                if (combined.size() > maximumCount)
                    return fail(RegexRewriteFailure::TooLarge);
            }
        }
        return combined;
    };

    std::function<std::optional<Vector<String>>(bool)> alternatives;
    // One alternative: concatenated items up to '|' or ')' (not consumed).
    auto sequence = [&](bool inGroup) -> std::optional<Vector<String>> {
        Vector<String> results { emptyString() };
        while (position < expression.length()) {
            auto character = expression[position];
            if (character == '|' || (character == ')' && inGroup))
                break;
            if (character == '(') {
                // A group: "(", "(?:" or an assertion/named group kept as written.
                size_t prefixLength = 1;
                if (expression.substring(position).startsWith("(?:"_s))
                    prefixLength = 3;
                else if (expression.substring(position).startsWith("(?"_s))
                    prefixLength = 2;
                auto prefix = expression.substring(position, prefixLength);
                position += prefixLength;
                auto inner = alternatives(true);
                if (!inner)
                    return std::nullopt;
                if (position >= expression.length() || expression[position] != ')')
                    return fail(RegexRewriteFailure::Unsupported);
                ++position;
                auto counted = countedQuantifier();
                size_t quantifierStart = position;
                if (!counted && position < expression.length() && (expression[position] == '*' || expression[position] == '+' || expression[position] == '?')) {
                    ++position;
                    if (position < expression.length() && expression[position] == '?')
                        ++position; // lazy
                }
                auto quantifier = expression.substring(quantifierStart, position - quantifierStart);
                bool quantified = counted || !quantifier.isEmpty();
                Vector<String> options;
                if (inner->size() == 1 || !quantified) {
                    if (inner->size() > 1 && prefixLength == 2)
                        return fail(RegexRewriteFailure::Unsupported);
                    for (auto& option : *inner) {
                        if (prefixLength == 3 && !quantified)
                            options.append(option);
                        else if (counted) {
                            auto repeated = repeat(makeString(prefix, option, ')'), counted->first, counted->second);
                            if (!repeated)
                                return std::nullopt;
                            options.append(WTF::move(*repeated));
                        } else
                            options.append(makeString(prefix, option, ')', quantifier));
                    }
                } else if (prefixLength == 2)
                    return fail(RegexRewriteFailure::Unsupported);
                else if (auto characterClass = asClass(*inner)) {
                    // One character from the alternatives, repeated.
                    if (counted) {
                        auto repeated = repeat(*characterClass, counted->first, counted->second);
                        if (!repeated)
                            return std::nullopt;
                        options.append(WTF::move(*repeated));
                    } else
                        options.append(makeString(*characterClass, quantifier));
                } else {
                    // "?" and finite counts: the union of the expansions.
                    unsigned minimum = 0;
                    std::optional<unsigned> maximum;
                    if (counted) {
                        minimum = counted->first;
                        maximum = counted->second;
                    } else if (quantifier[0] == '?')
                        maximum = 1;
                    if (!maximum)
                        return fail(RegexRewriteFailure::Unsupported);
                    if (*maximum > maximumRepetition)
                        return fail(RegexRewriteFailure::TooLarge);
                    auto optional = *inner;
                    optional.append(emptyString());
                    Vector<String> expanded { emptyString() };
                    for (unsigned i = 0; i < *maximum; ++i) {
                        auto next = product(expanded, i < minimum ? *inner : optional);
                        if (!next)
                            return std::nullopt;
                        expanded = WTF::move(*next);
                    }
                    // Repeated choices give the same string more than once.
                    ListHashSet<String> unique;
                    for (auto& option : expanded)
                        unique.add(option);
                    options = copyToVector(unique);
                }
                auto combined = product(results, options);
                if (!combined)
                    return std::nullopt;
                results = WTF::move(*combined);
                continue;
            }
            // A single atom: an escape, a character class or a character.
            size_t atomStart = position;
            String text;
            if (character == '\\') {
                // "\xHH" (checked by parse()) is one atom.
                bool hex = position + 1 < expression.length() && expression[position + 1] == 'x';
                position = std::min<size_t>(position + (hex ? 4 : 2), expression.length());
                if (!hex && position == atomStart + 2) {
                    if (auto replacement = builtInClass(expression[atomStart + 1], false))
                        text = *replacement;
                }
            } else if (character == '[') {
                StringBuilder builder;
                builder.append('[');
                size_t end = position + 1;
                if (end < expression.length() && expression[end] == '^')
                    builder.append(expression[end++]);
                if (end < expression.length() && expression[end] == ']')
                    builder.append(expression[end++]);
                while (end < expression.length() && expression[end] != ']') {
                    if (expression[end] == '\\' && end + 1 < expression.length()) {
                        auto escaped = expression[end + 1];
                        if (auto replacement = builtInClass(escaped, true))
                            builder.append(*replacement);
                        else if (escaped == 'D' || escaped == 'W' || escaped == 'S')
                            return fail(RegexRewriteFailure::Unsupported);
                        else
                            builder.append(expression.substring(end, 2));
                        end += 2;
                        continue;
                    }
                    builder.append(expression[end++]);
                }
                if (end < expression.length())
                    builder.append(']');
                position = std::min<size_t>(end + 1, expression.length());
                text = builder.toString();
            } else
                ++position;
            if (text.isNull())
                text = expression.substring(atomStart, position - atomStart).toString();
            // Assertions take no quantifier; a '{' after them stays literal.
            if (character != '^' && character != '$') {
                if (auto counted = countedQuantifier()) {
                    auto repeated = repeat(text, counted->first, counted->second);
                    if (!repeated)
                        return std::nullopt;
                    text = WTF::move(*repeated);
                }
            }
            for (auto& result : results)
                result = makeString(result, text);
        }
        return results;
    };
    alternatives = [&](bool inGroup) -> std::optional<Vector<String>> {
        Vector<String> results;
        while (true) {
            auto options = sequence(inGroup);
            if (!options)
                return std::nullopt;
            results.appendVector(WTF::move(*options));
            if (results.size() > maximumCount)
                return fail(RegexRewriteFailure::TooLarge);
            if (position >= expression.length() || expression[position] != '|')
                return results;
            ++position;
        }
    };
    auto results = alternatives(false);
    if (!results)
        return makeUnexpected(failure.value_or(RegexRewriteFailure::Unsupported));
    if (position != expression.length())
        return makeUnexpected(RegexRewriteFailure::Unsupported);
    for (auto& pattern : *results) {
        if (pattern.length() > maximumPatternLength)
            return makeUnexpected(RegexRewriteFailure::TooLarge);
    }
    return WTF::move(*results);
}

bool WebExtensionDeclarativeNetRequestURLFilter::isMemoryLimitError(const String& error)
{
    return error.startsWith(memoryLimitErrorPrefix);
}

std::expected<WebExtensionDeclarativeNetRequestURLFilter, String> WebExtensionDeclarativeNetRequestURLFilter::parse(const JSON::Object& condition, WebExtensionDeclarativeNetRequestURLFilterLimits limits)
{
    WebExtensionDeclarativeNetRequestURLFilter result;
    if (auto sensitive = condition.getValue("isUrlFilterCaseSensitive"_s)) {
        auto boolean = sensitive->asBoolean();
        if (!boolean)
            return makeUnexpected("isUrlFilterCaseSensitive must be a boolean."_s);
        result.caseSensitive = *boolean;
    }

    auto urlFilter = condition.getValue("urlFilter"_s);
    auto regexFilter = condition.getValue("regexFilter"_s);
    if (urlFilter && regexFilter)
        return makeUnexpected("Only one of urlFilter and regexFilter may be specified."_s);

    String input;
    if (urlFilter || regexFilter) {
        input = (urlFilter ? urlFilter : regexFilter)->asString();
        if (input.isEmpty())
            return makeUnexpected("URL filters must be non-empty strings."_s);
        if (input.length() > limits.maximumInputLength)
            return makeUnexpected("URL filter exceeds the native input limit."_s);
        for (auto character : StringView(input).codeUnits()) {
            if (!isASCII(character) || !character)
                return makeUnexpected("URL filters must contain ASCII characters without NUL."_s);
        }
    }

    size_t outputLength = 0;
    auto append = [&](String pattern) -> bool {
        if (result.patterns.size() >= limits.maximumPatternCount || pattern.length() > limits.maximumOutputLength - outputLength)
            return false;
        outputLength += pattern.length();
        result.patterns.append(WTF::move(pattern));
        return true;
    };
    auto limitError = makeString(memoryLimitErrorPrefix, "URL filter exceeds the native translation limit."_s);

    if (!urlFilter || regexFilter) {
        result.regularExpression = !!regexFilter;
        if (regexFilter) {
            // URLFilterParser uses Yarr's legacy mode with backreferences
            // disabled. It otherwise accepts \1 as octal and \k as literal k,
            // silently changing expressions supplied by an extension.
            for (size_t index = 0; index < input.length(); ++index) {
                if (input[index] != '\\' || index + 1 == input.length())
                    continue;
                auto escaped = input[++index];
                if (isASCIIDigit(escaped) || escaped == 'k' || escaped == 'g')
                    return makeUnexpected("Backreferences and numeric escapes are not supported in regexFilter."_s);
                if (isASCIIAlpha(escaped) && !StringView("fnrtvdDsSwWbBx"_s).contains(escaped))
                    return makeUnexpected("Unsupported escape in regexFilter."_s);
                if (escaped == 'x') {
                    if (index + 2 >= input.length() || !isASCIIHexDigit(input[index + 1]) || !isASCIIHexDigit(input[index + 2]))
                        return makeUnexpected("Hex escapes in regexFilter require two hexadecimal digits."_s);
                    if (input[index + 1] == '0' && input[index + 2] == '0')
                        return makeUnexpected("NUL escapes are not supported in regexFilter."_s);
                    index += 2;
                }
            }
        }
        if (regexFilter) {
            auto expanded = rewriteRegexForContentRules(input, limits.maximumPatternCount);
            if (!expanded) {
                if (expanded.error() == RegexRewriteFailure::TooLarge)
                    return makeUnexpected(makeString(memoryLimitErrorPrefix, "regexFilter expands beyond the native limits (repetition counts up to 64)."_s));
                return makeUnexpected("regexFilter cannot be expressed as native content rules ('*', '+' or '{m,}' on a group of alternatives longer than one character, alternatives in an assertion, or unbalanced groups)."_s);
            }
            for (auto& pattern : *expanded) {
                if (!append(WTF::move(pattern)))
                    return makeUnexpected(limitError);
            }
        } else if (!append(regexFilter ? WTF::move(input) : String(".*"_s)))
            return makeUnexpected(limitError);
    } else {
        if (input.startsWith("||*"_s))
            return makeUnexpected("A urlFilter must not begin with ||*."_s);

        StringView body(input);
        bool domainAnchor = body.startsWith("||"_s);
        bool startAnchor = !domainAnchor && body.startsWith('|');
        if (domainAnchor)
            body = body.substring(2);
        else if (startAnchor)
            body = body.substring(1);
        bool endAnchor = body.endsWith('|');
        if (endAnchor)
            body = body.substring(0, body.length() - 1);

        // A separator can consume no character only if the rest of the pattern
        // can also finish at end-of-URL. Only '*' and '^' permit that. Emitting
        // these suffix cases avoids unsupported disjunctions/lookarounds.
        size_t nullableSuffix = body.length();
        while (nullableSuffix && (body[nullableSuffix - 1] == '*' || body[nullableSuffix - 1] == '^'))
            --nullableSuffix;

        auto appendLiteral = [](StringBuilder& builder, char16_t character) {
            if (StringView("?+[(){}$|\\."_s).contains(character))
                builder.append('\\');
            builder.append(character);
        };
        auto translateSuffix = [&](const String& prefix, size_t start) -> bool {
            StringBuilder expression;
            expression.append(prefix);
            bool previousWasWildcard = false;
            for (size_t index = start; index < body.length(); ++index) {
                auto character = body[index];
                if (character == '^') {
                    if (index >= nullableSuffix && !append(makeString(expression.toString(), '$')))
                        return false;
                    expression.append("[^a-zA-Z0-9_.%\\-]"_s);
                } else if (character == '*') {
                    if (!previousWasWildcard)
                        expression.append(".*"_s);
                } else
                    appendLiteral(expression, character);
                previousWasWildcard = character == '*';
                if (expression.length() > limits.maximumOutputLength - outputLength)
                    return false;
            }
            if (endAnchor)
                expression.append('$');
            if (expression.isEmpty())
                expression.append(".*"_s);
            return append(expression.toString());
        };

        if (!domainAnchor) {
            if (!translateSuffix(startAnchor ? String("^"_s) : emptyString(), 0))
                return makeUnexpected(limitError);
        } else {
            // The start must be in the host, not in credentials. Merely making
            // userinfo optional is insufficient: a regex can choose the branch
            // without userinfo and match a credential prefix. Until the first
            // '/', '?' or '#', prohibit '@' in both the pattern and the rest of
            // the authority. Enumerate the points where a wildcard/separator
            // could cross that boundary, then translate the suffix normally.
            StringBuilder authority;
            authority.append("^[a-zA-Z][a-zA-Z0-9+.-]*://([^/?#@]*@)?([^/?#@:.]+\\.)*"_s);
            bool finished = false;
            bool previousWasWildcard = false;
            for (size_t index = 0; index < body.length(); ++index) {
                auto character = body[index];
                if (character == '/' || character == '?' || character == '#') {
                    appendLiteral(authority, character);
                    if (!translateSuffix(authority.toString(), index + 1))
                        return makeUnexpected(limitError);
                    finished = true;
                    break;
                }
                if (character == '@') {
                    // Earlier wildcard branches may still match '@' in a path.
                    finished = true;
                    break;
                }
                if (character == '*') {
                    if (!previousWasWildcard) {
                        if (!translateSuffix(makeString(authority.toString(), "[^/?#@]*[/?#].*"_s), index + 1))
                            return makeUnexpected(limitError);
                        authority.append("[^/?#@]*"_s);
                    }
                } else if (character == '^') {
                    if (index >= nullableSuffix && !append(makeString(authority.toString(), '$')))
                        return makeUnexpected(limitError);
                    if (!translateSuffix(makeString(authority.toString(), "[/?#]"_s), index + 1))
                        return makeUnexpected(limitError);
                    authority.append("[^a-zA-Z0-9_.%\\-@/?#]"_s);
                } else
                    appendLiteral(authority, character);
                previousWasWildcard = character == '*';
                if (authority.length() > limits.maximumOutputLength - outputLength)
                    return makeUnexpected(limitError);
            }
            if (!finished) {
                authority.append(endAnchor ? "$"_s : "[^/?#@]*([/?#].*)?$"_s);
                if (!append(authority.toString()))
                    return makeUnexpected(limitError);
            }
        }
    }

    // Use the same parser as content-rule compilation. A valid JavaScript/RE2
    // expression need not belong to WebCore's supported regular-expression
    // subset. Failure must not turn a restricted rule into a match-all rule.
    using namespace WebCore::ContentExtensions;
    for (auto& pattern : result.patterns) {
        CombinedURLFilters filters;
        URLFilterParser parser(filters);
        auto status = parser.addPattern(pattern, result.caseSensitive, 1);
        if (status != URLFilterParser::Ok && status != URLFilterParser::MatchesEverything)
            return makeUnexpected(makeString("Unsupported content-rule URL filter: "_s, URLFilterParser::statusString(status)));
    }
    return result;
}

} // namespace WebKit

#endif
