#include "../window_appearance.h"

#include <windows.h>

namespace zenny::gui
{
void configureAppIdentity()
{
}

void setNativeWindowIcon(Rid, const unsigned char *, int, int)
{
}

void configureMainWindowShape(Rid)
{
    // The system draws the rounding and the border of the window, and the
    // surface Zenny draws is square: the frame is left as Windows makes it.
}

int systemPrefersDark()
{
    // The personalization setting apps follow: 1 is light, 0 is dark.
    DWORD light = 1;
    DWORD size = sizeof(light);
    const LSTATUS status = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    if (status != ERROR_SUCCESS) {
        return -1;
    }
    return light == 0 ? 1 : 0;
}
} // namespace zenny::gui
