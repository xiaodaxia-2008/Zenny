#pragma once

#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace zenny::core
{
std::expected<std::string, std::string>
normalizeCompatibility(std::string_view text);
std::expected<std::string, std::string> normalizeOcrText(std::string_view text);
std::expected<std::string, std::string> extractOcrWords(std::string_view text);
std::vector<std::string> extractCjkOcrTokens(std::string_view text);
std::vector<std::string> extractOcrVersions(std::string_view text);
std::vector<std::string> extractOcrIdentifiers(std::string_view text);
std::vector<std::string> extractOcrPaths(std::string_view text);
std::vector<std::string> extractBrokenOcrIdentifiers(std::string_view text);
std::vector<std::string> extractOcrAlphanumericWords(std::string_view text);

struct RegexReplacementRule
{
    std::string pattern;
    std::string replacement;
};

std::expected<std::string, std::string>
applyRegexReplacements(std::string_view text,
                       const std::vector<RegexReplacementRule> &rules);

std::string extractEnglishWords(std::string_view text);

// Drops space separated context terms that already occur verbatim in the
// input text. Matching is ASCII case-insensitive and, for terms that start or
// end with an ASCII word character, respects word boundaries. Such a term
// cannot help choosing between correction candidates; keeping it only
// anchors the model to the current, possibly wrong, wording.
std::string excludeContextTerms(std::string_view context,
                                std::string_view input);
} // namespace zenny::core
