#include "../window_appearance.h"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/shape.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace zenny::gui
{
void configureAppIdentity()
{
    setenv("RAVEN_APP_ID", "com.myshawn.zenvox", 1);
}

void setNativeWindowIcon(Rid window, const unsigned char *pixels, int width,
                         int height)
{
    RNativeWindow native{};
    if (!Rwindow_get_native_handle(window, &native) ||
        native.system != R_WINDOW_SYSTEM_X11 || !native.display)
    {
        return;
    }
    auto *display = static_cast<Display *>(native.display);
    const auto handle = static_cast<Window>(native.window);
    std::vector<unsigned long> icon;
    icon.reserve(2 + static_cast<size_t>(width) * height);
    icon.push_back(width);
    icon.push_back(height);
    for (size_t i = 0; i < static_cast<size_t>(width) * height; ++i) {
        const auto *pixel = pixels + i * 4;
        icon.push_back((static_cast<unsigned long>(pixel[3]) << 24) |
                       (static_cast<unsigned long>(pixel[0]) << 16) |
                       (static_cast<unsigned long>(pixel[1]) << 8) | pixel[2]);
    }
    const auto property = XInternAtom(display, "_NET_WM_ICON", False);
    XChangeProperty(display, handle, property, XA_CARDINAL, 32, PropModeReplace,
                    reinterpret_cast<const unsigned char *>(icon.data()),
                    static_cast<int>(icon.size()));
    XClassHint hint{};
    hint.res_name = const_cast<char *>("zenvox");
    hint.res_class = const_cast<char *>("ZenVox");
    XSetClassHint(display, handle, &hint);
    XFlush(display);
}

namespace
{
void updateShape(Rid window, int, int, void *)
{
    const float ravenRadius = Rwindow_is_maximized(window) ? 0.0f : 12.0f;    if (const Rid surface = Rwidget_find(window, "windowSurface");
        surface != R_INVALID_ID)
    {
        Rborder_set_corner_radius(surface, ravenRadius, ravenRadius,
                                  ravenRadius, ravenRadius);
    }
    if (const Rid header = Rwidget_find(window, "headerBorder");
        header != R_INVALID_ID)
    {
        Rborder_set_corner_radius(header, ravenRadius, ravenRadius, 0.0f,
                                  0.0f);
    }

    RNativeWindow native{};
    if (!Rwindow_get_native_handle(window, &native) ||
        native.system != R_WINDOW_SYSTEM_X11 || !native.display)
    {
        return;
    }
    auto *display = static_cast<Display *>(native.display);
    const auto handle = static_cast<Window>(native.window);
    int eventBase = 0, errorBase = 0;
    if (!XShapeQueryExtension(display, &eventBase, &errorBase)) {
        return;
    }
    if (Rwindow_is_maximized(window)) {
        XShapeCombineMask(display, handle, ShapeBounding, 0, 0, None, ShapeSet);
        XFlush(display);
        return;
    }
    XWindowAttributes attributes{};
    if (!XGetWindowAttributes(display, handle, &attributes) ||
        attributes.width <= 0 || attributes.height <= 0)
    {
        return;
    }
    const int radius =
        std::min({static_cast<int>(std::lround(12 * Rwindow_get_scale(window))),
                  attributes.width / 2, attributes.height / 2});
    std::vector<XRectangle> rows;
    rows.reserve(attributes.height);
    for (int y = 0; y < attributes.height; ++y) {
        const double distance = std::max(
            0.0, radius - std::min(y + 0.5, attributes.height - y - 0.5));
        const int inset =
            radius > 0 ? static_cast<int>(
                             std::ceil(radius - std::sqrt(radius * radius -
                                                          distance * distance)))
                       : 0;
        rows.push_back(
            {static_cast<short>(inset), static_cast<short>(y),
             static_cast<unsigned short>(attributes.width - 2 * inset), 1});
    }
    XShapeCombineRectangles(display, handle, ShapeBounding, 0, 0, rows.data(),
                            static_cast<int>(rows.size()), ShapeSet, YXBanded);
    XFlush(display);
}

// The platform reports resize and state events in no guaranteed order: the
// resize callback can run while the window still counts as maximized, which
// leaves the restored window without its rounded corners. A cheap state watch
// re-applies the shape whenever the maximized state flips either way.
struct ShapeWatch
{
    Rid window;
    int maximized;
};

void watchShapeState(Rid, void *userData)
{
    auto &watch = *static_cast<ShapeWatch *>(userData);
    if (watch.window == R_INVALID_ID) {
        return;
    }
    const int maximized = Rwindow_is_maximized(watch.window) ? 1 : 0;
    if (maximized == watch.maximized) {
        return;
    }
    watch.maximized = maximized;
    updateShape(watch.window, 0, 0, nullptr);
}
} // namespace

void configureMainWindowShape(Rid window)
{
    updateShape(window, 0, 0, nullptr);
    Rwindow_set_resize_callback(window, updateShape, nullptr);
    static ShapeWatch watch{window, Rwindow_is_maximized(window) ? 1 : 0};
    static Rid watchTimer = R_INVALID_ID;
    if (watchTimer == R_INVALID_ID ||
        !Rtimer_is_valid(watchTimer))
    {
        watchTimer = Rtimer_create(0.25, R_TRUE, watchShapeState, &watch);
    }
}

int systemPrefersDark()
{
    // X11 and Wayland report no global dark mode: it is a setting of the
    // toolkit's theme, which Raven does not read.
    return -1;
}
} // namespace zenny::gui
