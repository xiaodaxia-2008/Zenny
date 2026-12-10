#include "../core/voice_overlay.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <xcb/xcb.h>

namespace zenny::core
{
namespace
{
constexpr std::uint16_t kOverlayWidth = 340;
constexpr std::uint16_t kOverlayHeight = 64;
constexpr std::uint16_t kBottomMargin = 32;

class XcbVoiceOverlay final : public VoiceOverlay
{
public:
    XcbVoiceOverlay(xcb_connection_t *connection, const xcb_screen_t *screen)
        : m_connection(connection), m_screen(screen)
    {
        m_window = xcb_generate_id(m_connection);
        const std::uint32_t values[] = {0x2d2d30u, 1u, XCB_EVENT_MASK_EXPOSURE};
        const std::int16_t x = static_cast<std::int16_t>(std::max<int>(
            8,
            (static_cast<int>(m_screen->width_in_pixels) - kOverlayWidth) / 2));
        const std::int16_t y = static_cast<std::int16_t>(
            std::max<int>(8, static_cast<int>(m_screen->height_in_pixels) -
                                 kOverlayHeight - kBottomMargin));
        xcb_create_window(
            m_connection, XCB_COPY_FROM_PARENT, m_window, m_screen->root, x, y,
            kOverlayWidth, kOverlayHeight, 1, XCB_WINDOW_CLASS_INPUT_OUTPUT,
            m_screen->root_visual,
            XCB_CW_BACK_PIXEL | XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK,
            values);

        m_gc = xcb_generate_id(m_connection);
        const std::uint32_t gcValues[] = {0xe8e8ecu, 0x2d2d30u};
        xcb_create_gc(m_connection, m_gc, m_window,
                      XCB_GC_FOREGROUND | XCB_GC_BACKGROUND, gcValues);
        xcb_flush(m_connection);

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
    void paint(const OverlayContent &content)
    {
        const xcb_rectangle_t bgRect{0, 0, kOverlayWidth, kOverlayHeight};
        const std::uint32_t bgColor[] = {0x2d2d30u};
        xcb_change_gc(m_connection, m_gc, XCB_GC_FOREGROUND, bgColor);
        xcb_poly_fill_rectangle(m_connection, m_window, m_gc, 1, &bgRect);

        const std::uint32_t fgColor[] = {0xe8e8ecu};
        xcb_change_gc(m_connection, m_gc, XCB_GC_FOREGROUND, fgColor);
        std::string line = content.title;
        if (!content.detail.empty()) {
            if (!line.empty()) {
                line += "  ";
            }
            line += content.detail;
        }
        if (line.size() > 64) {
            line.resize(61);
            line += "...";
        }
        if (!line.empty()) {
            xcb_image_text_8(m_connection,
                             static_cast<std::uint8_t>(line.size()), m_window,
                             m_gc, 16, 36, line.c_str());
        }
        xcb_flush(m_connection);
    }

    void runLoop()
    {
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
    }

    xcb_connection_t *m_connection = nullptr;
    const xcb_screen_t *m_screen = nullptr;
    xcb_window_t m_window = 0;
    xcb_gcontext_t m_gc = 0;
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
