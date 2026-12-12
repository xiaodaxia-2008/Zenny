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
    bool replaceSelection = false;
};

std::expected<void, std::string> typeTextToActiveWindow(std::string_view utf8);
std::expected<void, std::string>
copyTextToDesktopClipboard(std::string_view utf8);
std::expected<void, std::string>
outputTextToActiveWindow(std::string_view utf8, TextOutputOptions options);
std::expected<void, std::string>
replaceStreamedTextInActiveWindow(std::string_view previousUtf8,
                                  std::string_view nextUtf8,
                                  TextOutputOptions options = {});
std::expected<void, std::string> sendEnterKeyToActiveWindow();
} // namespace zenny::core
