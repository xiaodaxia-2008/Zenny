#include "../core/desktop_paste.h"

#include <X11/Xlib.h>
#include <X11/keysym.h>

extern "C" {
Bool XTestFakeKeyEvent(Display *, unsigned int, Bool, unsigned long);
}

namespace zenny::core
{
std::expected<void, std::string> sendPasteShortcut()
{
    Display *display = XOpenDisplay(nullptr);
    if (!display) {
        return std::unexpected("Cannot open the X11 display");
    }
    const KeyCode control = XKeysymToKeycode(display, XK_Control_L);
    const KeyCode v = XKeysymToKeycode(display, XK_V);
    if (!control || !v) {
        XCloseDisplay(display);
        return std::unexpected("Could not resolve X11 Ctrl+V keycodes");
    }
    bool sent = XTestFakeKeyEvent(display, control, True, CurrentTime);
    sent = XTestFakeKeyEvent(display, v, True, CurrentTime) && sent;
    sent = XTestFakeKeyEvent(display, v, False, CurrentTime) && sent;
    sent = XTestFakeKeyEvent(display, control, False, CurrentTime) && sent;
    XFlush(display);
    XCloseDisplay(display);
    if (!sent) {
        return std::unexpected("Could not send X11 paste shortcut");
    }
    return {};
}
} // namespace zenny::core
