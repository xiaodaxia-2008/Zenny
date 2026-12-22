#include "text_filter.h"
#include "ocr_artifact.h"
#include "ocr_stopwords.h"
#include <cstdlib>
#include <memory>
#include <regex>
#include <unordered_set>
#include <utf8proc.h>
#include <vector>

namespace zenny::core
{
namespace
{
bool isAsciiUpper(char c)
{
    return c >= 'A' && c <= 'Z';
}

bool isAsciiLower(char c)
{
    return c >= 'a' && c <= 'z';
}

bool isAsciiAlpha(char c)
{
    return isAsciiUpper(c) || isAsciiLower(c);
}

bool isAsciiDigit(char c)
{
    return c >= '0' && c <= '9';
}

bool isAsciiWord(char c)
{
    return isAsciiAlpha(c) || isAsciiDigit(c) || c == '_';
}

bool isAsciiSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' ||
           c == '\f';
}

bool isPathChar(char c)
{
    return isAsciiWord(c) || c == '.' || c == '~' || c == '-';
}

bool isBrokenIdChar(char c)
{
    return isAsciiWord(c) || c == '-' || c == '~';
}

bool isPathSeparator(char c)
{
    return c == '/' || c == '\\';
}

bool isPathDelimiterAscii(char c)
{
    if (isAsciiSpace(c)) {
        return true;
    }
    switch (c) {
    case ',':
    case ';':
    case ':':
    case '(':
    case ')':
    case '[':
    case ']':
    case '{':
    case '}':
    case '<':
    case '>':
    case '"':
    case '\'':
    case '`':
        return true;
    default:
        return false;
    }
}

std::size_t ocrExtensionLengthAt(std::string_view text, std::size_t pos)
{
    if (pos >= text.size() || text[pos] != '.') {
        return 0;
    }
    static constexpr std::string_view kExtensions[] = {
        "cmake", "json", "jpeg", "dylib", "html", "yaml", "toml", "scss",
        "cpp",   "hpp",  "cxx",  "hxx",   "java", "qrc",  "pro",  "txt",
        "yml",   "ini",  "cfg",  "conf",  "png",  "jpg",  "gif",  "svg",
        "ico",   "xml",  "css",  "less",  "exe",  "dll",  "lib",  "zip",
        "tar",   "bz2",  "bat",  "ps1",   "cmd",  "cc",   "hh",   "py",
        "rs",    "js",   "ts",   "go",    "ui",   "md",   "so",   "gz",
        "7z",    "sh",   "h",    "c",     "a",
    };
    const std::string_view rest = text.substr(pos + 1);
    for (const auto ext : kExtensions) {
        if (rest.starts_with(ext) &&
            (rest.size() == ext.size() || !isAsciiWord(rest[ext.size()])))
        {
            return 1 + ext.size();
        }
    }
    return 0;
}

bool endsWithOcrExtension(std::string_view text, std::size_t baseStart,
                          std::size_t end)
{
    if (end <= baseStart + 3) {
        return false;
    }
    const auto dot = text.rfind('.', end - 1);
    if (dot == std::string_view::npos || dot < baseStart + 3) {
        return false;
    }
    const auto extLen = ocrExtensionLengthAt(text, dot);
    return extLen > 0 && dot + extLen == end;
}
} // namespace

std::expected<std::string, std::string>
normalizeCompatibility(std::string_view text)
{
    if (text.empty()) {
        return std::string{};
    }
    utf8proc_uint8_t *buffer = nullptr;
    const auto size =
        utf8proc_map(reinterpret_cast<const utf8proc_uint8_t *>(text.data()),
                     static_cast<utf8proc_ssize_t>(text.size()), &buffer,
                     static_cast<utf8proc_option_t>(
                         UTF8PROC_STABLE | UTF8PROC_COMPAT | UTF8PROC_COMPOSE));
    std::unique_ptr<utf8proc_uint8_t, decltype(&std::free)> owner(buffer,
                                                                  &std::free);
    if (size < 0) {
        return std::unexpected(utf8proc_errmsg(size));
    }
    return std::string(reinterpret_cast<const char *>(buffer),
                       static_cast<std::size_t>(size));
}

std::expected<std::string, std::string> normalizeOcrText(std::string_view text)
{
    const auto normalized = normalizeCompatibility(text);
    if (!normalized) {
        return std::unexpected(normalized.error());
    }
    std::vector<utf8proc_int32_t> characters;
    for (std::size_t offset = 0; offset < normalized->size();) {
        utf8proc_int32_t character = 0;
        const auto size = utf8proc_iterate(
            reinterpret_cast<const utf8proc_uint8_t *>(normalized->data() +
                                                       offset),
            static_cast<utf8proc_ssize_t>(normalized->size() - offset),
            &character);
        if (size < 0) {
            return std::unexpected(utf8proc_errmsg(size));
        }
        offset += static_cast<std::size_t>(size);
        // QRegularExpression's default \s matches ASCII whitespace.
        if (character == ' ' || (character >= '\t' && character <= '\r')) {
            if (characters.empty() || characters.back() != ' ') {
                characters.push_back(' ');
            }
        }
        else {
            characters.push_back(character);
        }
    }
    const auto isSpace = [](utf8proc_int32_t character) {
        const auto category = utf8proc_category(character);
        return (character >= '\t' && character <= '\r') || character == 0x85 ||
               category == UTF8PROC_CATEGORY_ZS ||
               category == UTF8PROC_CATEGORY_ZL ||
               category == UTF8PROC_CATEGORY_ZP;
    };
    const auto isCjk = [](utf8proc_int32_t character) {
        return character >= 0x4e00 && character <= 0x9fff;
    };
    std::size_t first = 0;
    std::size_t last = characters.size();
    while (first < last && isSpace(characters[first])) {
        ++first;
    }
    while (last > first && isSpace(characters[last - 1])) {
        --last;
    }
    std::string result;
    result.reserve(normalized->size());
    for (auto i = first; i < last; ++i) {
        if (characters[i] == ' ' && i > first && i + 1 < last &&
            isCjk(characters[i - 1]) && isCjk(characters[i + 1]))
        {
            continue;
        }
        utf8proc_uint8_t encoded[4];
        const auto size = utf8proc_encode_char(characters[i], encoded);
        result.append(reinterpret_cast<const char *>(encoded),
                      static_cast<std::size_t>(size));
    }
    return result;
}

std::vector<std::string> extractCjkOcrTokens(std::string_view text)
{
    std::vector<std::string> result;
    std::string sequence;
    std::size_t count = 0;
    const auto flush = [&] {
        if (count >= 2 && !isChineseOcrStopWord(sequence)) {
            result.push_back(sequence);
        }
        sequence.clear();
        count = 0;
    };
    for (std::size_t offset = 0; offset < text.size();) {
        utf8proc_int32_t character = 0;
        const auto size = utf8proc_iterate(
            reinterpret_cast<const utf8proc_uint8_t *>(text.data() + offset),
            static_cast<utf8proc_ssize_t>(text.size() - offset), &character);
        if (size < 0) {
            flush();
            ++offset;
            continue;
        }
        if (character >= 0x4e00 && character <= 0x9fff) {
            sequence.append(
                text.substr(offset, static_cast<std::size_t>(size)));
            ++count;
        }
        else {
            flush();
        }
        offset += static_cast<std::size_t>(size);
    }
    flush();
    return result;
}

std::vector<std::string> extractOcrVersions(std::string_view text)
{
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    const auto word = [&](char c) {
        return digit(c) || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
               c == '_';
    };
    std::vector<std::string> result;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if ((text[i] != 'v' && text[i] != 'V') || (i > 0 && word(text[i - 1])))
        {
            continue;
        }
        std::size_t end = i + 1;
        while (end < text.size() && digit(text[end])) {
            ++end;
        }
        if (end == i + 1) {
            continue;
        }
        const auto firstDot = end;
        while (end + 1 < text.size() && text[end] == '.' &&
               digit(text[end + 1]))
        {
            end += 2;
            while (end < text.size() && digit(text[end])) {
                ++end;
            }
        }
        if (end != firstDot) {
            result.emplace_back(text.substr(i, end - i));
            i = end - 1;
        }
    }
    return result;
}

std::vector<std::string> extractOcrPaths(std::string_view text)
{
    if (text.empty()) {
        return {};
    }
    std::vector<std::string> result;
    bool atBoundary = true;
    for (std::size_t i = 0; i < text.size();) {
        const char c = text[i];
        if (isPathDelimiterAscii(c)) {
            atBoundary = true;
            ++i;
            continue;
        }
        const auto remaining = text.substr(i);
        if (remaining.starts_with("\xEF\xBC\x88") ||
            remaining.starts_with("\xEF\xBC\x89"))
        {
            atBoundary = true;
            i += 3;
            continue;
        }
        if (atBoundary && isPathChar(c)) {
            const auto start = i;
            std::size_t j = i;
            while (j < text.size() && isPathChar(text[j])) {
                ++j;
            }
            if (j < text.size() && isPathSeparator(text[j]) &&
                j + 1 < text.size() && isPathChar(text[j + 1]))
            {
                const auto baseStart = j + 1;
                std::size_t end = baseStart;
                while (end < text.size() && isPathChar(text[end])) {
                    ++end;
                }
                if (endsWithOcrExtension(text, baseStart, end)) {
                    result.emplace_back(text.substr(start, end - start));
                }
                atBoundary = false;
                i = end;
                continue;
            }
            if (endsWithOcrExtension(text, start, j)) {
                result.emplace_back(text.substr(start, j - start));
            }
            atBoundary = false;
            i = j;
            continue;
        }
        atBoundary = false;
        ++i;
    }
    return result;
}

std::vector<std::string> extractBrokenOcrIdentifiers(std::string_view text)
{
    if (text.empty()) {
        return {};
    }
    std::vector<std::string> result;
    for (std::size_t i = 0; i < text.size();) {
        if (!isBrokenIdChar(text[i])) {
            ++i;
            continue;
        }
        const auto start1 = i;
        std::size_t end1 = i;
        bool hasValidUnderscore1 = false;
        while (end1 < text.size() && isBrokenIdChar(text[end1])) {
            if (text[end1] == '_' && end1 > start1) {
                hasValidUnderscore1 = true;
            }
            ++end1;
        }
        if (!hasValidUnderscore1 || end1 >= text.size() ||
            !isAsciiSpace(text[end1]))
        {
            i = end1;
            continue;
        }
        std::size_t start2 = end1;
        while (start2 < text.size() && isAsciiSpace(text[start2])) {
            ++start2;
        }
        if (start2 >= text.size() || !isBrokenIdChar(text[start2])) {
            i = start2;
            continue;
        }
        std::size_t end2 = start2;
        std::size_t firstUnderscore2 = std::string_view::npos;
        while (end2 < text.size() && isBrokenIdChar(text[end2])) {
            if (text[end2] == '_' &&
                firstUnderscore2 == std::string_view::npos)
            {
                firstUnderscore2 = end2;
            }
            ++end2;
        }
        if (firstUnderscore2 == std::string_view::npos ||
            end2 - (firstUnderscore2 + 1) < 2)
        {
            i = start2;
            continue;
        }
        if (const auto extLen = ocrExtensionLengthAt(text, end2); extLen > 0) {
            end2 += extLen;
        }
        std::string match(text.substr(start1, end2 - start1));
        const auto oldSize = match.size();
        std::erase(match, ' ');
        if (match.size() != oldSize) {
            result.push_back(std::move(match));
        }
        i = end2;
    }
    return result;
}

std::vector<std::string> extractOcrIdentifiers(std::string_view text)
{
    if (text.empty()) {
        return {};
    }
    std::vector<std::string> result;
    for (std::size_t i = 0; i < text.size();) {
        const char c = text[i];
        if (isAsciiUpper(c)) {
            std::size_t j = i + 1;
            while (j < text.size() && isAsciiLower(text[j])) {
                ++j;
            }
            if (j > i + 1 && j < text.size() && isAsciiUpper(text[j])) {
                while (j < text.size() && isAsciiUpper(text[j])) {
                    ++j;
                    while (j < text.size() && isAsciiLower(text[j])) {
                        ++j;
                    }
                }
                if (j - i >= 4) {
                    result.emplace_back(text.substr(i, j - i));
                }
                i = j;
                continue;
            }
            i = j;
            continue;
        }
        if (isAsciiLower(c)) {
            std::size_t j = i;
            while (j < text.size() && isAsciiLower(text[j])) {
                ++j;
            }
            if (j < text.size() && text[j] == '_' && j + 1 < text.size() &&
                isAsciiLower(text[j + 1]))
            {
                j += 2;
                while (j < text.size() && isAsciiWord(text[j])) {
                    ++j;
                }
                if (j - i >= 4) {
                    result.emplace_back(text.substr(i, j - i));
                }
                i = j;
                continue;
            }
            if (j < text.size() && isAsciiUpper(text[j])) {
                ++j;
                while (j < text.size() && isAsciiAlpha(text[j])) {
                    ++j;
                }
                if (j - i >= 4) {
                    result.emplace_back(text.substr(i, j - i));
                }
                i = j;
                continue;
            }
            i = j;
            continue;
        }
        ++i;
    }
    return result;
}

std::vector<std::string> extractOcrAlphanumericWords(std::string_view text)
{
    const auto letter = [](unsigned char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    };
    const auto digit = [](unsigned char c) { return c >= '0' && c <= '9'; };
    const auto word = [&](unsigned char c) {
        return letter(c) || digit(c) || c == '_';
    };
    std::vector<std::string> result;
    for (std::size_t i = 0; i < text.size();) {
        if (!letter(text[i]) || (i > 0 && word(text[i - 1]))) {
            ++i;
            continue;
        }
        const auto start = i++;
        while (i < text.size() && (letter(text[i]) || digit(text[i]))) {
            ++i;
        }
        if (i - start >= 5 && (i == text.size() || !word(text[i]))) {
            result.emplace_back(text.substr(start, i - start));
        }
    }
    return result;
}

std::expected<std::string, std::string> extractOcrWords(std::string_view text)
{
    auto normalized = normalizeOcrText(text);
    if (!normalized) {
        return std::unexpected(normalized.error());
    }
    std::unordered_set<std::string> seen;
    std::string result;
    const auto append = [&](OcrTokenKind kind,
                            const std::vector<std::string> &tokens) {
        for (const auto &token : tokens) {
            if (!shouldKeepOcrToken(kind, token)) {
                continue;
            }
            std::string key;
            for (std::size_t i = 0; i < token.size();) {
                utf8proc_int32_t c = 0;
                const auto n = utf8proc_iterate(
                    reinterpret_cast<const utf8proc_uint8_t *>(token.data() +
                                                               i),
                    static_cast<utf8proc_ssize_t>(token.size() - i), &c);
                if (n < 0) {
                    break;
                }
                utf8proc_uint8_t bytes[4];
                const auto length =
                    utf8proc_encode_char(utf8proc_tolower(c), bytes);
                key.append(reinterpret_cast<const char *>(bytes),
                           static_cast<std::size_t>(length));
                i += static_cast<std::size_t>(n);
            }
            if (seen.insert(std::move(key)).second) {
                if (!result.empty()) {
                    result += ' ';
                }
                result += token;
            }
        }
    };
    append(OcrTokenKind::Path, extractOcrPaths(*normalized));
    append(OcrTokenKind::Identifier, extractBrokenOcrIdentifiers(*normalized));
    append(OcrTokenKind::Identifier, extractOcrIdentifiers(*normalized));
    append(OcrTokenKind::Version, extractOcrVersions(*normalized));
    append(OcrTokenKind::Word, extractOcrAlphanumericWords(*normalized));
    append(OcrTokenKind::Cjk, extractCjkOcrTokens(*normalized));
    return result;
}

std::string extractEnglishWords(std::string_view text)
{
    std::string output;
    std::unordered_set<std::string> seen;
    std::size_t begin = 0;
    const auto letter = [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    };
    while (begin < text.size()) {
        while (begin < text.size() && !letter(text[begin])) {
            ++begin;
        }
        auto end = begin;
        while (end < text.size() && letter(text[end])) {
            ++end;
        }
        if (end - begin >= 3) {
            const auto word = text.substr(begin, end - begin);
            std::string key(word.size(), '\0');
            for (std::size_t i = 0; i < word.size(); ++i) {
                const char c = word[i];
                key[i] = (c >= 'A' && c <= 'Z')
                             ? static_cast<char>(c - 'A' + 'a')
                             : c;
            }
            if (seen.insert(std::move(key)).second) {
                if (!output.empty()) {
                    output.push_back(' ');
                }
                output.append(word);
            }
        }
        begin = end;
    }
    return output;
}

std::expected<std::string, std::string>
applyRegexReplacements(std::string_view text,
                       const std::vector<RegexReplacementRule> &rules)
{
    if (text.empty() || rules.empty()) {
        return std::string(text);
    }
    std::string output(text);
    for (const auto &rule : rules) {
        if (rule.pattern.empty()) {
            continue;
        }
        try {
            const std::regex re(rule.pattern, std::regex_constants::ECMAScript);
            output = std::regex_replace(output, re, rule.replacement);
        }
        catch (const std::regex_error &error) {
            return std::unexpected(std::string("invalid regex '") +
                                   rule.pattern + "': " + error.what());
        }
    }
    return output;
}

namespace
{
char asciiLower(char c)
{
    return isAsciiUpper(c) ? static_cast<char>(c - 'A' + 'a') : c;
}

bool termOccursInInput(std::string_view term, std::string_view loweredInput)
{
    std::string loweredTerm(term);
    for (auto &c : loweredTerm) {
        c = asciiLower(c);
    }
    if (loweredTerm.empty()) {
        return false;
    }
    const bool checkLeft = isAsciiWord(loweredTerm.front());
    const bool checkRight = isAsciiWord(loweredTerm.back());
    auto pos = loweredInput.find(loweredTerm);
    while (pos != std::string_view::npos) {
        const bool leftOk =
            !checkLeft || pos == 0 || !isAsciiWord(loweredInput[pos - 1]);
        const auto end = pos + loweredTerm.size();
        const bool rightOk = !checkRight || end >= loweredInput.size() ||
                             !isAsciiWord(loweredInput[end]);
        if (leftOk && rightOk) {
            return true;
        }
        pos = loweredInput.find(loweredTerm, pos + 1);
    }
    return false;
}
} // namespace

std::string excludeContextTerms(std::string_view context,
                                std::string_view input)
{
    if (context.empty() || input.empty()) {
        return std::string(context);
    }
    std::string loweredInput(input);
    for (auto &c : loweredInput) {
        c = asciiLower(c);
    }
    std::string result;
    std::size_t index = 0;
    while (index < context.size()) {
        const auto end = context.find(' ', index);
        const auto term = context.substr(index, end == std::string_view::npos
                                                    ? std::string_view::npos
                                                    : end - index);
        index = end == std::string_view::npos ? context.size() : end + 1;
        if (term.empty() || termOccursInInput(term, loweredInput)) {
            continue;
        }
        if (!result.empty()) {
            result += ' ';
        }
        result += term;
    }
    return result;
}
} // namespace zenny::core
