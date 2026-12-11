#include "window_appearance.h"
#include "app_icon_png.h"

namespace zenny::gui
{
void setAppWindowIcon(Rid window)
{
    int width = 0;
    int height = 0;
    auto *pixels =
        Rimage_decode(kAppIconPng.data(), kAppIconPng.size(), &width, &height);
    if (pixels) {
        if (width > 0 && height > 0) {
            Rwindow_set_icon(window, pixels, width, height);
            setNativeWindowIcon(window, pixels, width, height);
        }
        Rpixels_free(pixels);
    }
}
} // namespace zenny::gui
