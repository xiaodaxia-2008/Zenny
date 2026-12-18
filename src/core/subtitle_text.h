#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace zenny::core
{
inline bool isSubtitleTrailingPunctuation(std::uint32_t codepoint)
{
    switch (codepoint) {
    case 0x21:   // !
    case 0x2C:   // ,
    case 0x2E:   // .
    case 0x3A:   // :
    case 0x3B:   // ;
    case 0x3F:   // ?
    case 0x3002: // 。
    case 0xFF0C: // ，
    case 0x3001: // 、
    case 0xFF1B: // ；
    case 0xFF1A: // ：
    case 0xFF01: // ！
    case 0xFF1F: // ？
    case 0x2026: // …
    case 0x2014: // —
    case 0x2013: // –
    case 0xFF5E: // ～
    case 0xFF0E: // ．
    case 0xFE50: // ﹐
    case 0xFE51: // ﹑
    case 0xFE52: // ﹒
    case 0xFE54: // ﹔
    case 0xFE56: // ﹖
    case 0x30FB: // ・
        return true;
    default:
        return false;
    }
}

inline bool isSubtitleSpace(std::uint32_t codepoint)
{
    return codepoint == 0x20 || codepoint == 0x09 || codepoint == 0x0A ||
           codepoint == 0x0D || codepoint == 0x0B || codepoint == 0x0C ||
           codepoint == 0x3000 || codepoint == 0xA0;
}

inline bool decodeUtf8At(std::string_view text, std::size_t index,
                         std::uint32_t &codepoint, std::size_t &length)
{
    if (index >= text.size()) {
        return false;
    }
    const auto first = static_cast<unsigned char>(text[index]);
    if (first < 0x80) {
        codepoint = first;
        length = 1;
        return true;
    }
    if ((first & 0xE0u) == 0xC0u && index + 1 < text.size()) {
        codepoint = static_cast<std::uint32_t>(first & 0x1Fu) << 6 |
                    (static_cast<unsigned char>(text[index + 1]) & 0x3Fu);
        length = 2;
        return true;
    }
    if ((first & 0xF0u) == 0xE0u && index + 2 < text.size()) {
        codepoint = static_cast<std::uint32_t>(first & 0x0Fu) << 12 |
                    (static_cast<unsigned char>(text[index + 1]) & 0x3Fu) << 6 |
                    (static_cast<unsigned char>(text[index + 2]) & 0x3Fu);
        length = 3;
        return true;
    }
    if ((first & 0xF8u) == 0xF0u && index + 3 < text.size()) {
        codepoint = static_cast<std::uint32_t>(first & 0x07u) << 18 |
                    (static_cast<unsigned char>(text[index + 1]) & 0x3Fu)
                        << 12 |
                    (static_cast<unsigned char>(text[index + 2]) & 0x3Fu) << 6 |
                    (static_cast<unsigned char>(text[index + 3]) & 0x3Fu);
        length = 4;
        return true;
    }
    codepoint = first;
    length = 1;
    return true;
}

// Removes whitespace and the trailing punctuation mark(s) of a subtitle line.
inline std::string normalizeSubtitleText(std::string text)
{
    while (!text.empty()) {
        std::size_t start = text.size() - 1;
        while (start > 0 &&
               (static_cast<unsigned char>(text[start]) & 0xC0u) == 0x80u)
        {
            --start;
        }
        std::uint32_t codepoint = 0;
        std::size_t length = 0;
        if (!decodeUtf8At(text, start, codepoint, length) ||
            start + length != text.size())
        {
            break;
        }
        if (isSubtitleTrailingPunctuation(codepoint) ||
            isSubtitleSpace(codepoint))
        {
            text.erase(start);
            continue;
        }
        break;
    }
    std::size_t leading = 0;
    while (leading < text.size()) {
        std::uint32_t codepoint = 0;
        std::size_t length = 0;
        if (!decodeUtf8At(text, leading, codepoint, length) ||
            !isSubtitleSpace(codepoint))
        {
            break;
        }
        leading += length;
    }
    if (leading > 0) {
        text.erase(0, leading);
    }
    return text;
}
} // namespace zenny::core
