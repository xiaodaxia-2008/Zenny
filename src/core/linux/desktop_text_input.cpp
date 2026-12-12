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
        // wl-copy + ydotool works in every native Wayland app; AT-SPI only
        // works when the focused control exposes editable text.
        auto wayland = outputTextWithWayland(text, options);
        if (wayland) {
            return wayland;
        }
        auto atspi = outputTextWithAtspi(text, options);
        if (atspi) {
            return atspi;
        }
        return std::unexpected(wayland.error() + "; " + atspi.error());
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
    if (waylandSession()) {
        auto wayland = copyTextWithWayland(text);
        if (wayland) {
            return wayland;
        }
        return copyTextWithX11(text).or_else([&](const std::string &) {
            return wayland;
        });
    }
    return copyTextWithX11(text);
}

std::expected<void, std::string>
replaceStreamedTextInActiveWindow(std::string_view previousUtf8,
                                  std::string_view nextUtf8,
                                  TextOutputOptions options)
{
    if (waylandSession()) {
        auto wayland =
            replaceStreamedTextWithWayland(previousUtf8, nextUtf8, options);
        if (wayland) {
            return wayland;
        }
        auto atspi =
            replaceStreamedTextWithAtspi(previousUtf8, nextUtf8, options);
        if (atspi) {
            return atspi;
        }
        return std::unexpected(wayland.error() + "; " + atspi.error());
    }
    auto result = replaceStreamedTextWithX11(previousUtf8, nextUtf8, options);
    return result
               ? std::move(result)
               : replaceStreamedTextWithAtspi(previousUtf8, nextUtf8, options);
}

std::expected<void, std::string> sendEnterKeyToActiveWindow()
{
    if (waylandSession()) {
        auto wayland = sendEnterWithWayland();
        if (wayland) {
            return wayland;
        }
        auto atspi = sendEnterWithAtspi();
        if (atspi) {
            return atspi;
        }
        return std::unexpected(wayland.error() + "; " + atspi.error());
    }
    auto result = sendEnterWithX11();
    return result ? std::move(result) : sendEnterWithAtspi();
}
} // namespace zenny::core
