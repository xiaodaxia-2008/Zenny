#pragma once

#include <expected>
#include <string>
#include <string_view>

namespace zenny::core
{
struct TextOutputOptions
{
    bool useClipboard = false;
    bool copyToClipboard = false;
    bool restoreClipboard = true;
};

std::expected<void, std::string> typeTextToActiveWindow(std::string_view utf8);
std::expected<void, std::string>
outputTextToActiveWindow(std::string_view utf8, TextOutputOptions options);
} // namespace zenny::core
