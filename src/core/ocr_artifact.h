#pragma once

#include <string_view>

namespace zenny::core
{
enum class OcrTokenKind
{
    Path,
    Identifier,
    Version,
    Cjk,
    Word
};

bool looksLikeOcrArtifact(std::string_view token);
bool shouldKeepOcrToken(OcrTokenKind kind, std::string_view token);
} // namespace zenny::core
