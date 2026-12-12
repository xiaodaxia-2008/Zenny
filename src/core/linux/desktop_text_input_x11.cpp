#include "../desktop_text_input.h"
#include "desktop_text_input_backends.h"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>

#include <chrono>
#include <functional>
#include <future>
#include <mutex>
#include <queue>
#include <thread>

extern "C" Bool XTestFakeKeyEvent(Display *, unsigned int, Bool, unsigned long);

namespace zenny::core
{
namespace
{
using Result = std::expected<void, std::string>;
using namespace std::chrono_literals;

// X11 clipboard data belongs to a live window. Keep one connection and serve
// selection requests on its own thread for as long as Zenny owns the clipboard.
class Clipboard
{
public:
    Clipboard() : m_thread([this] { run(); })
    {
    }

    ~Clipboard()
    {
        {
            std::lock_guard lock(m_mutex);
            m_stop = true;
        }
        m_thread.join();
    }

    Result output(std::string text, TextOutputOptions options, size_t erase)
    {
        auto task = std::make_shared<std::packaged_task<Result()>>(
            [this, text = std::move(text), options, erase] {
                return outputOnThread(text, options, erase);
            });
        auto result = task->get_future();
        {
            std::lock_guard lock(m_mutex);
            m_tasks.push([task] { (*task)(); });
        }
        return result.get();
    }

    Result enter()
    {
        auto task = std::make_shared<std::packaged_task<Result()>>([this] {
            if (!m_display) {
                return Result(std::unexpected("Cannot open X11 display"));
            }
            return key(XK_Return)
                       ? Result{}
                       : Result(std::unexpected("Cannot send Enter"));
        });
        auto result = task->get_future();
        {
            std::lock_guard lock(m_mutex);
            m_tasks.push([task] { (*task)(); });
        }
        return result.get();
    }

    Result copy(std::string text)
    {
        auto task = std::make_shared<std::packaged_task<Result()>>(
            [this, text = std::move(text)] { return copyOnThread(text); });
        auto result = task->get_future();
        {
            std::lock_guard lock(m_mutex);
            m_tasks.push([task] { (*task)(); });
        }
        return result.get();
    }

private:
    void run()
    {
        m_display = XOpenDisplay(nullptr);
        if (m_display) {
            m_window = XCreateSimpleWindow(
                m_display, DefaultRootWindow(m_display), 0, 0, 1, 1, 0, 0, 0);
            m_clipboard = XInternAtom(m_display, "CLIPBOARD", False);
            m_utf8 = XInternAtom(m_display, "UTF8_STRING", False);
            m_targets = XInternAtom(m_display, "TARGETS", False);
            m_property = XInternAtom(m_display, "ZENNY_CLIPBOARD", False);
        }
        for (;;) {
            std::function<void()> task;
            {
                std::lock_guard lock(m_mutex);
                if (m_stop) {
                    break;
                }
                if (!m_tasks.empty()) {
                    task = std::move(m_tasks.front());
                    m_tasks.pop();
                }
            }
            if (task) {
                task();
            }
            pump();
            std::this_thread::sleep_for(5ms);
        }
        if (m_display) {
            XDestroyWindow(m_display, m_window);
            XCloseDisplay(m_display);
        }
    }

    void pump()
    {
        if (!m_display) {
            return;
        }
        while (XPending(m_display)) {
            XEvent event{};
            XNextEvent(m_display, &event);
            if (event.type != SelectionRequest) {
                continue;
            }
            const auto &request = event.xselectionrequest;
            XEvent reply{};
            reply.xselection.type = SelectionNotify;
            reply.xselection.display = request.display;
            reply.xselection.requestor = request.requestor;
            reply.xselection.selection = request.selection;
            reply.xselection.target = request.target;
            reply.xselection.time = request.time;
            reply.xselection.property = None;
            Atom property =
                request.property == None ? request.target : request.property;
            if (request.target == m_targets) {
                Atom targets[] = {m_targets, m_utf8, XA_STRING};
                XChangeProperty(m_display, request.requestor, property, XA_ATOM,
                                32, PropModeReplace,
                                reinterpret_cast<unsigned char *>(targets), 3);
                reply.xselection.property = property;
            }
            else if (request.target == m_utf8 || request.target == XA_STRING) {
                XChangeProperty(
                    m_display, request.requestor, property, request.target, 8,
                    PropModeReplace,
                    reinterpret_cast<const unsigned char *>(m_text.data()),
                    static_cast<int>(m_text.size()));
                reply.xselection.property = property;
            }
            XSendEvent(m_display, request.requestor, False, 0, &reply);
            XFlush(m_display);
        }
    }

    std::expected<std::string, std::string> snapshot()
    {
        if (XGetSelectionOwner(m_display, m_clipboard) == None) {
            return std::string{};
        }
        if (XGetSelectionOwner(m_display, m_clipboard) == m_window) {
            return m_text;
        }
        XDeleteProperty(m_display, m_window, m_property);
        XConvertSelection(m_display, m_clipboard, m_utf8, m_property, m_window,
                          CurrentTime);
        XFlush(m_display);
        const auto until = std::chrono::steady_clock::now() + 1s;
        while (std::chrono::steady_clock::now() < until) {
            XEvent event{};
            if (XCheckTypedWindowEvent(m_display, m_window, SelectionNotify,
                                       &event))
            {
                if (event.xselection.property == None) {
                    return std::unexpected(
                        "Clipboard cannot be preserved as UTF-8 text");
                }
                Atom type;
                int format;
                unsigned long count, remaining;
                unsigned char *data = nullptr;
                int status = XGetWindowProperty(
                    m_display, m_window, m_property, 0, 4 * 1024 * 1024, True,
                    AnyPropertyType, &type, &format, &count, &remaining, &data);
                if (status != Success || type != m_utf8 || format != 8 ||
                    remaining)
                {
                    if (data) {
                        XFree(data);
                    }
                    return std::unexpected(
                        "Clipboard cannot be preserved as UTF-8 text");
                }
                std::string value;
                if (data) {
                    value.assign(reinterpret_cast<char *>(data), count);
                }
                if (data) {
                    XFree(data);
                }
                return value;
            }
            std::this_thread::sleep_for(5ms);
        }
        return std::unexpected("Timed out reading clipboard");
    }

    bool key(KeySym symbol)
    {
        auto code = XKeysymToKeycode(m_display, symbol);
        if (!code) {
            return false;
        }
        bool ok = XTestFakeKeyEvent(m_display, code, True, CurrentTime);
        ok = XTestFakeKeyEvent(m_display, code, False, CurrentTime) && ok;
        XFlush(m_display);
        return ok;
    }

    Result outputOnThread(const std::string &text, TextOutputOptions options,
                          size_t erase)
    {
        if (!m_display) {
            return std::unexpected("Cannot open X11 display");
        }
        if (text.empty() && !erase) {
            return {};
        }
        Window focus;
        int revert;
        XGetInputFocus(m_display, &focus, &revert);
        if (focus == None || focus == PointerRoot) {
            return std::unexpected("No focused X11 input window");
        }
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        for (;;) {
            char keys[32]{};
            XQueryKeymap(m_display, keys);
            bool pressed = false;
            for (KeySym symbol :
                 {XK_Control_L, XK_Control_R, XK_Shift_L, XK_Shift_R, XK_Alt_L,
                  XK_Alt_R, XK_Super_L, XK_Super_R})
            {
                const auto code = XKeysymToKeycode(m_display, symbol);
                pressed |= code && (keys[code / 8] & (1 << (code % 8)));
            }
            if (!pressed) {
                break;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                return std::unexpected("Shortcut modifiers remain pressed");
            }
            pump();
            std::this_thread::sleep_for(10ms);
        }
        const bool restore =
            options.restoreClipboard && !options.copyToClipboard;
        std::string previous;
        if (restore && !text.empty()) {
            auto captured = snapshot();
            if (!captured) {
                return std::unexpected(captured.error());
            }
            previous = std::move(*captured);
        }
        if (!text.empty()) {
            m_text = text;
            XSetSelectionOwner(m_display, m_clipboard, m_window, CurrentTime);
            XSync(m_display, False);
            if (XGetSelectionOwner(m_display, m_clipboard) != m_window) {
                return std::unexpected("Cannot own X11 clipboard");
            }
        }
        if (options.replaceSelection && !key(XK_BackSpace)) {
            return std::unexpected("Cannot replace selected text");
        }
        for (size_t i = 0; i < erase; ++i) {
            if (!key(XK_BackSpace)) {
                return std::unexpected("Cannot send Backspace");
            }
        }
        if (!text.empty()) {
            auto ctrl = XKeysymToKeycode(m_display, XK_Control_L);
            auto v = XKeysymToKeycode(m_display, XK_v);
            if (!ctrl || !v) {
                return std::unexpected("Cannot resolve Ctrl+V keys");
            }
            bool ok = XTestFakeKeyEvent(m_display, ctrl, True, CurrentTime);
            ok = XTestFakeKeyEvent(m_display, v, True, CurrentTime) && ok;
            ok = XTestFakeKeyEvent(m_display, v, False, CurrentTime) && ok;
            ok = XTestFakeKeyEvent(m_display, ctrl, False, CurrentTime) && ok;
            XFlush(m_display);
            if (!ok) {
                return std::unexpected("Cannot send Ctrl+V");
            }
            const auto until = std::chrono::steady_clock::now() + 250ms;
            while (std::chrono::steady_clock::now() < until) {
                pump();
                std::this_thread::sleep_for(5ms);
            }
            if (restore &&
                XGetSelectionOwner(m_display, m_clipboard) == m_window)
            {
                m_text = std::move(previous);
            }
        }
        return {};
    }

    Result copyOnThread(const std::string &text)
    {
        if (!m_display) {
            return std::unexpected("Cannot open X11 display");
        }
        m_text = text;
        XSetSelectionOwner(m_display, m_clipboard, m_window, CurrentTime);
        XSync(m_display, False);
        if (XGetSelectionOwner(m_display, m_clipboard) != m_window) {
            return std::unexpected("Cannot own X11 clipboard");
        }
        return {};
    }

    Display *m_display = nullptr;
    Window m_window = None;
    Atom m_clipboard = None, m_utf8 = None, m_targets = None, m_property = None;
    std::string m_text;
    std::mutex m_mutex;
    std::queue<std::function<void()>> m_tasks;
    bool m_stop = false;
    std::thread m_thread;
};

Clipboard &clipboard()
{
    static Clipboard instance;
    return instance;
}
} // namespace

Result outputTextWithX11(std::string_view text, TextOutputOptions options)
{
    return clipboard().output(std::string(text), options, 0);
}

Result copyTextWithX11(std::string_view text)
{
    return clipboard().copy(std::string(text));
}

Result replaceStreamedTextWithX11(std::string_view previous,
                                  std::string_view next,
                                  TextOutputOptions options)
{
    size_t count = 0;
    for (unsigned char c : previous) {
        if ((c & 0xc0) != 0x80) {
            ++count;
        }
    }
    return clipboard().output(std::string(next), options, count);
}

Result sendEnterWithX11()
{
    return clipboard().enter();
}
} // namespace zenny::core
