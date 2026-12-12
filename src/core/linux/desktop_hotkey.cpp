#include "../desktop_hotkey.h"
#include "desktop_hotkey_backends.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <string>

namespace zenny::core
{
namespace
{
bool kdeDesktop()
{
    const char *desktop = std::getenv("XDG_CURRENT_DESKTOP");
    if (!desktop) {
        return false;
    }
    std::string value(desktop);
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char character) {
                       return static_cast<char>(std::toupper(character));
                   });
    return value.find("KDE") != std::string::npos;
}
} // namespace

std::unique_ptr<DesktopHotkey> createDesktopHotkey()
{
    if (const char *session = std::getenv("XDG_SESSION_TYPE")) {
        if (std::string_view(session) == "wayland") {
            return kdeDesktop() ? createKdePortalHotkey()
                                : createPortalHotkey();
        }
    }
    if (const char *display = std::getenv("WAYLAND_DISPLAY");
        display && *display)
    {
        return kdeDesktop() ? createKdePortalHotkey() : createPortalHotkey();
    }
    return createX11Hotkey();
}
} // namespace zenny::core
