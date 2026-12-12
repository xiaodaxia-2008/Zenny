#include "../desktop_text_input.h"
#include "desktop_text_input_backends.h"

#include <cstdlib>

namespace zenny::core
{
namespace
{
bool waylandSession()
{
    if (const char *session = std::getenv("XDG_SESSION_TYPE")) {
        if (std::string_view(session) == "wayland") {
            return true;
        }
    }
    const char *display = std::getenv("WAYLAND_DISPLAY");
    return display && *display;
}
} // namespace

std::expected<void, std::string>
outputTextToActiveWindow(std::string_view text, TextOutputOptions options)
{
    if (waylandSession()) {
        return outputTextWithAtspi(text, options);
    }
    auto result = outputTextWithX11(text, options);
    return result ? std::move(result) : outputTextWithAtspi(text, options);
}

std::expected<void, std::string> typeTextToActiveWindow(std::string_view text)
{
    return outputTextToActiveWindow(text, {});
}

std::expected<void, std::string>
copyTextToDesktopClipboard(std::string_view text)
{
    return copyTextWithX11(text);
}

std::expected<void, std::string>
replaceStreamedTextInActiveWindow(std::string_view previousUtf8,
                                  std::string_view nextUtf8,
                                  TextOutputOptions options)
{
    if (waylandSession()) {
        return replaceStreamedTextWithAtspi(previousUtf8, nextUtf8, options);
    }
    auto result = replaceStreamedTextWithX11(previousUtf8, nextUtf8, options);
    return result
               ? std::move(result)
               : replaceStreamedTextWithAtspi(previousUtf8, nextUtf8, options);
}

std::expected<void, std::string> sendEnterKeyToActiveWindow()
{
    if (waylandSession()) {
        return sendEnterWithAtspi();
    }
    auto result = sendEnterWithX11();
    return result ? std::move(result) : sendEnterWithAtspi();
}
} // namespace zenny::core
