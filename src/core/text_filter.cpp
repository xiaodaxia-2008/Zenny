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
const std::string &ocrExtensions()
{
    static const std::string pattern =
        R"(\.(?:cmake|json|jpeg|dylib|html|yaml|toml|scss|cpp|hpp|cxx|hxx|java|qrc|pro|txt|yml|ini|cfg|conf|png|jpg|gif|svg|ico|xml|css|less|exe|dll|lib|zip|tar|bz2|bat|ps1|cmd|cc|hh|py|rs|js|ts|go|ui|md|so|gz|7z|sh|h|c|a)(?![A-Za-z0-9_]))";
    return pattern;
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
    static const std::regex pattern(
        R"re((?:^|[\s,;:()\[\]{}<>"'\x60]|（|）)(?:[\w.~\-]+[\\/])?[\w.~\-]{3,})re" +
        ocrExtensions());
    std::vector<std::string> result;
    for (std::cregex_iterator
             it(text.data(), text.data() + text.size(), pattern),
         end;
         it != end; ++it)
    {
        auto match = it->str();
        const auto first =
            match.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrst"
                                "uvwxyz0123456789.~-_\\/");
        if (first != std::string::npos) {
            result.push_back(match.substr(first));
        }
    }
    return result;
}

std::vector<std::string> extractBrokenOcrIdentifiers(std::string_view text)
{
    if (text.empty()) {
        return {};
    }
    static const std::regex pattern(
        R"([\w\-~]+_[\w\-~]*\s+[\w\-~]*_[\w\-~]{2,})" + std::string("(?:") +
        ocrExtensions() + ")?");
    std::vector<std::string> result;
    for (std::cregex_iterator
             it(text.data(), text.data() + text.size(), pattern),
         end;
         it != end; ++it)
    {
        auto match = it->str();
        const auto oldSize = match.size();
        std::erase(match, ' ');
        if (match.size() != oldSize) {
            result.push_back(std::move(match));
        }
    }
    return result;
}

std::vector<std::string> extractOcrIdentifiers(std::string_view text)
{
    if (text.empty()) {
        return {};
    }
    static const std::regex pattern(
        R"([A-Z][a-z]+(?:[A-Z][a-z]*)+|[a-z]+_[a-z][\w]*|[a-z]+[A-Z][a-zA-Z]*)");
    std::vector<std::string> result;
    for (std::cregex_iterator
             it(text.data(), text.data() + text.size(), pattern),
         end;
         it != end; ++it)
    {
        if (it->length() >= 4) {
            result.emplace_back(it->str());
        }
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
} // namespace zenny::core
