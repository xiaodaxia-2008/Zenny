#include "../window_appearance.h"

#include <windows.h>

#include <dwmapi.h>

namespace
{
// DWMWA_BORDER_COLOR and DWMWA_COLOR_NONE: Windows 11 22H2 attributes that
// older SDK headers do not declare.
constexpr DWORD kBorderColorAttribute = 34;
constexpr DWORD kColorNone = 0xFFFFFFFEu;
} // namespace

namespace zenny::gui
{
void configureAppIdentity()
{
}

void setNativeWindowIcon(Rid, const unsigned char *, int, int)
{
}

void configureMainWindowShape(Rid window)
{
    RNativeWindow native{};
    if (!Rwindow_get_native_handle(window, &native) ||
        native.system != R_WINDOW_SYSTEM_WIN32 || !native.window)
    {
        return;
    }
    // The frame draws a one pixel border along the outline of the window,
    // rounded with the radius of the system. The surface Zenny draws rounds
    // its corners with its own radius, so that border shows as a light
    // crescent in the transparent corner. The surface covers the whole
    // window: the border of the frame is not wanted.
    DWORD color = kColorNone;
    (void)DwmSetWindowAttribute(reinterpret_cast<HWND>(native.window),
                                kBorderColorAttribute, &color, sizeof(color));
}
} // namespace zenny::gui
