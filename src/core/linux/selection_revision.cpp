#include "../selection_revision.h"
#include "selection_revision_backends.h"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/extensions/XInput2.h>
#include <X11/keysym.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <thread>

namespace zenny::core
{
namespace
{
using DisplayPtr = std::unique_ptr<Display, decltype(&XCloseDisplay)>;
using namespace std::chrono_literals;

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

Window topLevel(Display *display, Window window)
{
    const Window root = DefaultRootWindow(display);
    while (window != None && window != root) {
        Window rootReturn = None, parent = None, *children = nullptr;
        unsigned int count = 0;
        if (!XQueryTree(display, window, &rootReturn, &parent, &children,
                        &count))
        {
            return None;
        }
        if (children) {
            XFree(children);
        }
        if (parent == root) {
            return window;
        }
        window = parent;
    }
    return None;
}

std::expected<std::string, std::string>
readSelection(Display *display, Window requestor, Window focus)
{
    const Window owner = XGetSelectionOwner(display, XA_PRIMARY);
    if (owner == None || topLevel(display, owner) != topLevel(display, focus)) {
        return std::unexpected("No selected text in the focused window");
    }
    const Atom utf8 = XInternAtom(display, "UTF8_STRING", False);
    const Atom property =
        XInternAtom(display, "ZENNY_SELECTION_REVISION", False);
    XDeleteProperty(display, requestor, property);
    XConvertSelection(display, XA_PRIMARY, utf8, property, requestor,
                      CurrentTime);
    XFlush(display);
    const auto deadline = std::chrono::steady_clock::now() + 1500ms;
    while (std::chrono::steady_clock::now() < deadline) {
        XEvent event{};
        if (XCheckTypedWindowEvent(display, requestor, SelectionNotify, &event))
        {
            if (event.xselection.property == None) {
                return std::unexpected("Selection does not provide UTF-8 text");
            }
            Atom type = None;
            int format = 0;
            unsigned long count = 0, remaining = 0;
            unsigned char *data = nullptr;
            const int status = XGetWindowProperty(
                display, requestor, property, 0, 4 * 1024 * 1024, True,
                AnyPropertyType, &type, &format, &count, &remaining, &data);
            std::string text;
            if (status == Success && type == utf8 && format == 8 &&
                !remaining && data)
            {
                text.assign(reinterpret_cast<const char *>(data), count);
            }
            if (data) {
                XFree(data);
            }
            if (status != Success || type != utf8 || format != 8 || remaining) {
                return std::unexpected("Cannot read selected text");
            }
            if (XGetSelectionOwner(display, XA_PRIMARY) != owner) {
                return std::unexpected("Selection changed during revision");
            }
            return text;
        }
        std::this_thread::sleep_for(10ms);
    }
    return std::unexpected("Timed out reading selected text");
}

bool waitForModifiers(Display *display)
{
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    do {
        char keys[32]{};
        XQueryKeymap(display, keys);
        bool pressed = false;
        for (KeySym symbol :
             {XK_Control_L, XK_Control_R, XK_Shift_L, XK_Shift_R, XK_Alt_L,
              XK_Alt_R, XK_Super_L, XK_Super_R, XK_ISO_Level3_Shift})
        {
            const auto code = XKeysymToKeycode(display, symbol);
            pressed |= code && (keys[code / 8] & (1 << (code % 8)));
        }
        if (!pressed) {
            return true;
        }
        std::this_thread::sleep_for(10ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

bool hasInputEvents(Display *display, int opcode)
{
    bool input = false;
    XSync(display, False);
    while (XPending(display)) {
        XEvent event{};
        XNextEvent(display, &event);
        auto &cookie = event.xcookie;
        if (event.type == GenericEvent && cookie.extension == opcode &&
            XGetEventData(display, &cookie))
        {
            if (cookie.evtype == XI_RawKeyPress ||
                cookie.evtype == XI_RawButtonPress)
            {
                input = true;
            }
            XFreeEventData(display, &cookie);
        }
    }
    return input;
}

std::string trim(std::string text)
{
    const auto blank = [](unsigned char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    const auto begin = std::find_if_not(text.begin(), text.end(), blank);
    const auto end = std::find_if_not(text.rbegin(), text.rend(), blank).base();
    return begin < end ? std::string(begin, end) : std::string{};
}
} // namespace

std::expected<void, std::string> reviseActiveSelection(
    const std::function<
        std::expected<std::string, std::string>(std::string_view)> &revise,
    TextOutputOptions options)
{
    if (!revise) {
        return std::unexpected("No revision handler");
    }
    if (waylandSession()) {
        return reviseSelectionWithAtspi(revise, options);
    }
    DisplayPtr display(XOpenDisplay(nullptr), XCloseDisplay);
    if (!display) {
        return std::unexpected("Cannot open X11 display");
    }
    if (!waitForModifiers(display.get())) {
        return std::unexpected("Shortcut modifiers remain pressed");
    }
    Window focus = None;
    int revert = 0;
    XGetInputFocus(display.get(), &focus, &revert);
    if (focus == None || focus == PointerRoot) {
        return std::unexpected("No focused input window");
    }
    int opcode = 0, event = 0, error = 0, major = 2, minor = 0;
    if (!XQueryExtension(display.get(), "XInputExtension", &opcode, &event,
                         &error) ||
        XIQueryVersion(display.get(), &major, &minor) != Success)
    {
        return std::unexpected("XInput 2 is required for selection revision");
    }
    unsigned char bits[XIMaskLen(XI_RawButtonPress)]{};
    XISetMask(bits, XI_RawKeyPress);
    XISetMask(bits, XI_RawButtonPress);
    XIEventMask mask{XIAllMasterDevices, sizeof(bits), bits};
    if (XISelectEvents(display.get(), DefaultRootWindow(display.get()), &mask,
                       1) != Success)
    {
        return std::unexpected("Cannot monitor input during revision");
    }
    const Window requestor = XCreateSimpleWindow(
        display.get(), DefaultRootWindow(display.get()), 0, 0, 1, 1, 0, 0, 0);
    auto selection = readSelection(display.get(), requestor, focus);
    if (!selection) {
        return std::unexpected(selection.error());
    }
    if (trim(*selection).empty()) {
        return std::unexpected("No selected text");
    }
    if (hasInputEvents(display.get(), opcode)) {
        return std::unexpected("Input changed during revision");
    }
    auto revised = revise(*selection);
    if (!revised) {
        return std::unexpected(revised.error());
    }
    auto text = trim(std::move(*revised));
    if (text.empty() || text == *selection) {
        return {};
    }
    Window currentFocus = None;
    XGetInputFocus(display.get(), &currentFocus, &revert);
    if (currentFocus != focus || hasInputEvents(display.get(), opcode)) {
        return std::unexpected("Target or input changed during revision");
    }
    auto current = readSelection(display.get(), requestor, focus);
    XGetInputFocus(display.get(), &currentFocus, &revert);
    if (!current || *current != *selection || currentFocus != focus ||
        hasInputEvents(display.get(), opcode))
    {
        return std::unexpected("Selection changed during revision");
    }
    options.replaceSelection = true;
    auto result = outputTextToActiveWindow(text, options);
    if (!result) {
        return std::unexpected("Revision input: " + result.error());
    }
    return {};
}
} // namespace zenny::core
