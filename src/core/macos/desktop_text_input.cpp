#include "../desktop_text_input.h"

namespace zenny::core
{
std::expected<void, std::string> outputTextToActiveWindow(std::string_view text,
                                                          TextOutputOptions)
{
    return typeTextToActiveWindow(text);
}

std::expected<void, std::string> typeTextToActiveWindow(std::string_view)
{
    return std::unexpected("direct text input is not supported on macOS");
}

std::expected<void, std::string>
replaceStreamedTextInActiveWindow(std::string_view, std::string_view nextUtf8,
                                  TextOutputOptions options)
{
    return outputTextToActiveWindow(nextUtf8, options);
}

std::expected<void, std::string> sendEnterKeyToActiveWindow()
{
    return std::unexpected("direct text input is not supported on macOS");
}
} // namespace zenny::core
