#include "../voice_overlay.h"

#include <X11/Xlib.h>
#include <X11/Xresource.h>
#include <X11/extensions/Xrandr.h>
#include <X11/extensions/shape.h>
#include <cairo/cairo-xcb.h>
#include <gio/gio.h>
#include <pango/pangocairo.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <xcb/xcb.h>

namespace zenny::core
{
namespace
{
constexpr std::uint16_t kOverlayWidth = 340;
constexpr std::uint16_t kOverlayHeight = 64;
constexpr int kOverlayRadius = 14;
constexpr std::uint16_t kBottomMargin = 32;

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

class WaylandNotificationOverlay final : public VoiceOverlay
{
public:
    explicit WaylandNotificationOverlay(GDBusConnection *connection)
        : m_connection(connection)
    {
        m_thread = std::thread([this] { runLoop(); });
    }

    ~WaylandNotificationOverlay() override
    {
        {
            std::lock_guard lock(m_mutex);
            m_stop = true;
        }
        m_cv.notify_all();
        if (m_thread.joinable()) {
            m_thread.join();
        }
        hide();
        g_object_unref(m_connection);
    }

    void show(const OverlayContent &content) override
    {
        std::lock_guard lock(m_mutex);
        m_content = content;
        m_hasHideDeadline = false;
        // Plasma does not present a transient notification with a zero timeout
        // as a popup. Keep it alive long enough for any recording and close it
        // explicitly when the overlay is hidden.
        notify(60 * 60 * 1000);
        m_cv.notify_all();
    }

    void hideAfter(int milliseconds) override
    {
        std::lock_guard lock(m_mutex);
        if (milliseconds <= 0) {
            m_hasHideDeadline = false;
            close();
        }
        else {
            m_hideDeadline = std::chrono::steady_clock::now() +
                             std::chrono::milliseconds(milliseconds);
            m_hasHideDeadline = true;
        }
        m_cv.notify_all();
    }

    void hide() override
    {
        std::lock_guard lock(m_mutex);
        m_hasHideDeadline = false;
        close();
        m_cv.notify_all();
    }

private:
    void runLoop()
    {
        std::unique_lock lock(m_mutex);
        while (!m_stop) {
            if (!m_hasHideDeadline) {
                m_cv.wait(lock,
                          [&] { return m_stop || m_hasHideDeadline; });
                continue;
            }
            const auto deadline = m_hideDeadline;
            if (m_cv.wait_until(lock, deadline, [&] {
                    return m_stop || !m_hasHideDeadline ||
                           m_hideDeadline != deadline;
                }))
            {
                continue;
            }
            close();
            m_hasHideDeadline = false;
        }
    }

    void notify(int timeout)
    {
        GVariantBuilder actions;
        g_variant_builder_init(&actions, G_VARIANT_TYPE("as"));
        GVariantBuilder hints;
        g_variant_builder_init(&hints, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&hints, "{sv}", "transient",
                              g_variant_new_boolean(TRUE));
        g_variant_builder_add(&hints, "{sv}", "desktop-entry",
                              g_variant_new_string("com.myshawn.zenvox"));
        g_variant_builder_add(&hints, "{sv}", "urgency",
                              g_variant_new_byte(m_content.busy ? 2 : 1));
        const std::string summary =
            m_content.title.empty() ? "ZenVox" : "ZenVox " + m_content.title;
        GError *error = nullptr;
        GVariant *reply = g_dbus_connection_call_sync(
            m_connection, "org.freedesktop.Notifications",
            "/org/freedesktop/Notifications", "org.freedesktop.Notifications",
            "Notify",
            g_variant_new("(susss@as@a{sv}i)", "ZenVox", m_id, "",
                          summary.c_str(), m_content.detail.c_str(),
                          g_variant_builder_end(&actions),
                          g_variant_builder_end(&hints), timeout),
            G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 1000, nullptr,
            &error);
        if (reply) {
            g_variant_get(reply, "(u)", &m_id);
            g_variant_unref(reply);
        }
        else if (error && error->message) {
            spdlog::error("[overlay] notification failed: {}", error->message);
        }
        g_clear_error(&error);
    }

    void close()
    {
        if (!m_id) {
            return;
        }
        GError *error = nullptr;
        GVariant *reply = g_dbus_connection_call_sync(
            m_connection, "org.freedesktop.Notifications",
            "/org/freedesktop/Notifications", "org.freedesktop.Notifications",
            "CloseNotification", g_variant_new("(u)", m_id), nullptr,
            G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, &error);
        if (reply) {
            g_variant_unref(reply);
        }
        g_clear_error(&error);
        m_id = 0;
    }

    GDBusConnection *m_connection;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    OverlayContent m_content;
    std::uint32_t m_id = 0;
    std::chrono::steady_clock::time_point m_hideDeadline;
    bool m_hasHideDeadline = false;
    bool m_stop = false;
    std::thread m_thread;
};

class XcbVoiceOverlay final : public VoiceOverlay
{
public:
    XcbVoiceOverlay(xcb_connection_t *connection, const xcb_screen_t *screen)
        : m_connection(connection), m_screen(screen)
    {
        m_window = xcb_generate_id(m_connection);
        const std::uint32_t values[] = {0x2d2d30u, 1u, XCB_EVENT_MASK_EXPOSURE};
        xcb_create_window(
            m_connection, XCB_COPY_FROM_PARENT, m_window, m_screen->root, 0, 0,
            kOverlayWidth, kOverlayHeight, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
            m_screen->root_visual,
            XCB_CW_BACK_PIXEL | XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK,
            values);

        constexpr char opacityName[] = "_NET_WM_WINDOW_OPACITY";
        const auto cookie = xcb_intern_atom(
            m_connection, 0, sizeof(opacityName) - 1, opacityName);
        if (auto *reply = xcb_intern_atom_reply(m_connection, cookie, nullptr))
        {
            m_opacityAtom = reply->atom;
            std::free(reply);
        }

        m_gc = xcb_generate_id(m_connection);
        const std::uint32_t gcValues[] = {0xe8e8ecu, 0x2d2d30u};
        xcb_create_gc(m_connection, m_gc, m_window,
                      XCB_GC_FOREGROUND | XCB_GC_BACKGROUND, gcValues);
        xcb_flush(m_connection);

        auto depth = xcb_screen_allowed_depths_iterator(m_screen);
        xcb_visualtype_t *visual = nullptr;
        for (; depth.rem && !visual; xcb_depth_next(&depth)) {
            auto visuals = xcb_depth_visuals_iterator(depth.data);
            for (; visuals.rem; xcb_visualtype_next(&visuals)) {
                if (visuals.data->visual_id == m_screen->root_visual) {
                    visual = visuals.data;
                    break;
                }
            }
        }
        if (visual) {
            m_surface = cairo_xcb_surface_create(m_connection, m_window, visual,
                                                 kOverlayWidth, kOverlayHeight);
        }
        m_thread = std::thread([this] { runLoop(); });
    }

    ~XcbVoiceOverlay() override
    {
        {
            std::lock_guard lock(m_mutex);
            m_stop = true;
        }
        m_cv.notify_all();
        if (m_thread.joinable()) {
            m_thread.join();
        }
        if (m_connection) {
            if (m_surface) {
                cairo_surface_destroy(m_surface);
            }
            xcb_free_gc(m_connection, m_gc);
            xcb_destroy_window(m_connection, m_window);
            xcb_flush(m_connection);
            xcb_disconnect(m_connection);
        }
    }

    void show(const OverlayContent &content) override
    {
        std::lock_guard lock(m_mutex);
        m_content = content;
        m_visible = true;
        m_hasHideDeadline = false;
        m_dirty = true;
        m_cv.notify_all();
    }

    void hideAfter(int milliseconds) override
    {
        std::lock_guard lock(m_mutex);
        if (milliseconds <= 0) {
            m_visible = false;
            m_hasHideDeadline = false;
            m_dirty = true;
        }
        else {
            m_hideDeadline = std::chrono::steady_clock::now() +
                             std::chrono::milliseconds(milliseconds);
            m_hasHideDeadline = true;
        }
        m_cv.notify_all();
    }

    void hide() override
    {
        std::lock_guard lock(m_mutex);
        m_visible = false;
        m_hasHideDeadline = false;
        m_dirty = true;
        m_cv.notify_all();
    }

private:
    void position(Display *display)
    {
        int monitorX = 0, monitorY = 0;
        int monitorWidth = m_screen->width_in_pixels;
        int monitorHeight = m_screen->height_in_pixels;
        m_scale = 1.0;
        if (display) {
            if (const char *resources = XResourceManagerString(display)) {
                if (auto database = XrmGetStringDatabase(resources)) {
                    char *type = nullptr;
                    XrmValue value{};
                    if (XrmGetResource(database, "Xft.dpi", "Xft.Dpi", &type,
                                       &value) &&
                        value.addr)
                    {
                        char *end = nullptr;
                        const double dpi = std::strtod(value.addr, &end);
                        if (end != value.addr && std::isfinite(dpi)) {
                            m_scale = std::clamp(dpi / 96.0, 0.75, 3.0);
                        }
                    }
                    XrmDestroyDatabase(database);
                }
            }

            int pointX = -1, pointY = -1;
            Window focus = None;
            int revert = 0;
            XGetInputFocus(display, &focus, &revert);
            if (focus != None && focus != PointerRoot) {
                XWindowAttributes attributes{};
                Window child = None;
                int x = 0, y = 0;
                if (XGetWindowAttributes(display, focus, &attributes) &&
                    XTranslateCoordinates(display, focus,
                                          DefaultRootWindow(display), 0, 0, &x,
                                          &y, &child))
                {
                    pointX = x + attributes.width / 2;
                    pointY = y + attributes.height / 2;
                }
            }
            if (pointX < 0 || pointY < 0) {
                Window root, child;
                int winX, winY;
                unsigned int mask;
                XQueryPointer(display, DefaultRootWindow(display), &root,
                              &child, &pointX, &pointY, &winX, &winY, &mask);
            }
            int count = 0;
            auto *monitors = XRRGetMonitors(display, DefaultRootWindow(display),
                                            True, &count);
            int selected = -1;
            for (int i = 0; i < count; ++i) {
                const auto &monitor = monitors[i];
                if (pointX >= monitor.x && pointX < monitor.x + monitor.width &&
                    pointY >= monitor.y && pointY < monitor.y + monitor.height)
                {
                    selected = i;
                    break;
                }
                if (monitor.primary) {
                    selected = i;
                }
            }
            if (selected >= 0) {
                const auto &monitor = monitors[selected];
                monitorX = monitor.x;
                monitorY = monitor.y;
                monitorWidth = monitor.width;
                monitorHeight = monitor.height;
            }
            if (monitors) {
                XRRFreeMonitors(monitors);
            }
        }
        m_width =
            std::min(monitorWidth, std::max(1, static_cast<int>(std::lround(
                                                   kOverlayWidth * m_scale))));
        m_height = std::min(monitorHeight,
                            std::max(1, static_cast<int>(std::lround(
                                            kOverlayHeight * m_scale))));
        const int margin =
            static_cast<int>(std::lround(kBottomMargin * m_scale));
        const std::uint32_t geometry[] = {
            static_cast<std::uint32_t>(monitorX + (monitorWidth - m_width) / 2),
            static_cast<std::uint32_t>(
                monitorY + std::max(0, monitorHeight - m_height - margin)),
            static_cast<std::uint32_t>(m_width),
            static_cast<std::uint32_t>(m_height)};
        xcb_configure_window(m_connection, m_window,
                             XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
                                 XCB_CONFIG_WINDOW_WIDTH |
                                 XCB_CONFIG_WINDOW_HEIGHT,
                             geometry);
        if (display) {
            int eventBase = 0, errorBase = 0;
            if (XShapeQueryExtension(display, &eventBase, &errorBase)) {
                const int radius = std::min(
                    {static_cast<int>(std::lround(kOverlayRadius * m_scale)),
                     m_width / 2, m_height / 2});
                std::vector<XRectangle> rows;
                rows.reserve(m_height);
                for (int y = 0; y < m_height; ++y) {
                    const double distance = std::max(
                        0.0, radius - std::min(y + 0.5, m_height - y - 0.5));
                    const int inset =
                        radius > 0
                            ? static_cast<int>(std::ceil(
                                  radius - std::sqrt(radius * radius -
                                                     distance * distance)))
                            : 0;
                    rows.push_back(
                        {static_cast<short>(inset), static_cast<short>(y),
                         static_cast<unsigned short>(m_width - 2 * inset), 1});
                }
                // Ensure the window resize has reached the server before a
                // separate Xlib connection changes its bounding shape.
                const auto barrier = xcb_get_input_focus(m_connection);
                std::free(
                    xcb_get_input_focus_reply(m_connection, barrier, nullptr));
                XShapeCombineRectangles(
                    display, m_window, ShapeBounding, 0, 0, rows.data(),
                    static_cast<int>(rows.size()), ShapeSet, YXBanded);
                XSync(display, False);
            }
        }
        if (m_surface) {
            cairo_xcb_surface_set_size(m_surface, m_width, m_height);
        }
    }

    void paint(const OverlayContent &content)
    {
        if (!m_surface) {
            return;
        }
        if (m_opacityAtom != XCB_ATOM_NONE) {
            const auto opacity = static_cast<std::uint32_t>(
                std::clamp(content.opacity, 0.0, 1.0) *
                std::numeric_limits<std::uint32_t>::max());
            xcb_change_property(m_connection, XCB_PROP_MODE_REPLACE, m_window,
                                m_opacityAtom, XCB_ATOM_CARDINAL, 32, 1,
                                &opacity);
        }
        auto *cr = cairo_create(m_surface);
        cairo_set_source_rgb(cr, 0.176, 0.176, 0.188);
        cairo_paint(cr);
        cairo_set_source_rgb(cr, 0.91, 0.91, 0.93);
        auto *layout = pango_cairo_create_layout(cr);
        pango_cairo_context_set_resolution(pango_layout_get_context(layout),
                                           96.0 * m_scale);
        auto *font = pango_font_description_from_string("Sans 11");
        pango_layout_set_font_description(layout, font);
        const int padding = static_cast<int>(std::lround(16 * m_scale));
        pango_layout_set_width(layout, std::max(1, m_width - 2 * padding) *
                                           PANGO_SCALE);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
        std::string line = content.title;
        if (!content.detail.empty()) {
            if (!line.empty()) {
                line += "  ";
            }
            line += content.detail;
        }
        pango_layout_set_text(layout, line.c_str(), -1);
        int height = 0;
        pango_layout_get_pixel_size(layout, nullptr, &height);
        cairo_move_to(cr, padding, (m_height - height) / 2.0);
        pango_cairo_show_layout(cr, layout);
        pango_font_description_free(font);
        g_object_unref(layout);
        cairo_destroy(cr);
        cairo_surface_flush(m_surface);
        xcb_flush(m_connection);
    }

    void runLoop()
    {
        XrmInitialize();
        Display *display = XOpenDisplay(nullptr);
        bool mapped = false;
        while (true) {
            OverlayContent content;
            bool visible = false;
            bool dirty = false;
            {
                std::unique_lock lock(m_mutex);
                if (!m_stop && !m_dirty) {
                    if (m_hasHideDeadline) {
                        m_cv.wait_until(lock, m_hideDeadline);
                    }
                    else {
                        m_cv.wait_for(lock, std::chrono::milliseconds(100));
                    }
                }
                if (m_stop) {
                    break;
                }
                if (m_hasHideDeadline &&
                    std::chrono::steady_clock::now() >= m_hideDeadline)
                {
                    m_hasHideDeadline = false;
                    m_visible = false;
                    m_dirty = true;
                }
                visible = m_visible;
                dirty = m_dirty;
                content = m_content;
                m_dirty = false;
            }

            while (xcb_generic_event_t *event =
                       xcb_poll_for_event(m_connection))
            {
                if ((event->response_type & ~0x80) == XCB_EXPOSE && mapped) {
                    dirty = true;
                }
                std::free(event);
            }

            if (visible && !mapped) {
                position(display);
                xcb_map_window(m_connection, m_window);
                mapped = true;
                dirty = true;
            }
            else if (!visible && mapped) {
                xcb_unmap_window(m_connection, m_window);
                xcb_flush(m_connection);
                mapped = false;
            }
            if (visible && dirty) {
                paint(content);
            }
        }
        if (display) {
            XCloseDisplay(display);
        }
    }

    xcb_connection_t *m_connection = nullptr;
    const xcb_screen_t *m_screen = nullptr;
    xcb_window_t m_window = 0;
    xcb_gcontext_t m_gc = 0;
    xcb_atom_t m_opacityAtom = XCB_ATOM_NONE;
    cairo_surface_t *m_surface = nullptr;
    double m_scale = 1.0;
    int m_width = kOverlayWidth;
    int m_height = kOverlayHeight;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    OverlayContent m_content;
    bool m_visible = false;
    bool m_dirty = false;
    bool m_stop = false;
    bool m_hasHideDeadline = false;
    std::chrono::steady_clock::time_point m_hideDeadline;
    std::thread m_thread;
};
} // namespace

std::unique_ptr<VoiceOverlay> createVoiceOverlay()
{
    if (waylandSession()) {
        GError *error = nullptr;
        auto *connection = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
        g_clear_error(&error);
        if (connection) {
            return std::make_unique<WaylandNotificationOverlay>(connection);
        }
        return {};
    }
    int screenNumber = 0;
    xcb_connection_t *connection = xcb_connect(nullptr, &screenNumber);
    if (!connection || xcb_connection_has_error(connection)) {
        if (connection) {
            xcb_disconnect(connection);
        }
        return {};
    }
    const xcb_setup_t *setup = xcb_get_setup(connection);
    xcb_screen_iterator_t iter = xcb_setup_roots_iterator(setup);
    for (int i = 0; i < screenNumber && iter.rem > 0; ++i) {
        xcb_screen_next(&iter);
    }
    if (!iter.rem || !iter.data) {
        xcb_disconnect(connection);
        return {};
    }
    return std::make_unique<XcbVoiceOverlay>(connection, iter.data);
}
} // namespace zenny::core
