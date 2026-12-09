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
std::string extractEnglishWords(std::string_view text);
} // namespace zenny::core
