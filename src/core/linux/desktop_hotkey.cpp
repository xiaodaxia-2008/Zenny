#include "../desktop_hotkey.h"
#include "desktop_hotkey_backends.h"

#include <cstdlib>

namespace zenny::core
{
std::unique_ptr<DesktopHotkey> createDesktopHotkey()
{
    if (const char *session = std::getenv("XDG_SESSION_TYPE")) {
        if (std::string_view(session) == "wayland") {
            return createPortalHotkey();
        }
    }
    if (const char *display = std::getenv("WAYLAND_DISPLAY");
        display && *display)
    {
        return createPortalHotkey();
    }
    return createX11Hotkey();
}
} // namespace zenny::core
