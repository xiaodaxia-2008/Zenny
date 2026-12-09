#include "core/screen_capture.h"

#include <chrono>
#include <cstdlib>
#include <memory>
#include <thread>
#include <xcb/xcb.h>

int main()
{
    if (!std::getenv("ZENNY_TEST_DESKTOP_CAPTURE")) {
        return 77;
    }
    int screenNumber = 0;
    const std::unique_ptr<xcb_connection_t, decltype(&xcb_disconnect)>
        connection(xcb_connect(nullptr, &screenNumber), &xcb_disconnect);
    if (!connection || xcb_connection_has_error(connection.get())) {
        return 77;
    }
    auto screens = xcb_setup_roots_iterator(xcb_get_setup(connection.get()));
    for (int i = 0; i < screenNumber && screens.rem; ++i) {
        xcb_screen_next(&screens);
    }
    if (!screens.rem) {
        return 77;
    }
    const auto *screen = screens.data;
    const auto pointer =
        std::unique_ptr<xcb_query_pointer_reply_t, decltype(&std::free)>(
            xcb_query_pointer_reply(
                connection.get(),
                xcb_query_pointer(connection.get(), screen->root), nullptr),
            &std::free);
    if (!pointer) {
        return 77;
    }
    const auto window = xcb_generate_id(connection.get());
    const std::uint32_t background = screen->white_pixel;
    xcb_create_window(connection.get(), XCB_COPY_FROM_PARENT, window,
                      screen->root, 40, 40, 100, 80, 0,
                      XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual,
                      XCB_CW_BACK_PIXEL, &background);
    xcb_map_window(connection.get(), window);
    xcb_flush(connection.get());
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    xcb_warp_pointer(connection.get(), XCB_NONE, window, 0, 0, 0, 0, 40, 40);
    xcb_flush(connection.get());
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const auto result = zenny::core::captureContextWindow();
    xcb_warp_pointer(connection.get(), XCB_NONE, screen->root, 0, 0, 0, 0,
                     pointer->root_x, pointer->root_y);
    xcb_destroy_window(connection.get(), window);
    xcb_flush(connection.get());
    if (!result || result->size() < 54 || (*result)[0] != 'B' ||
        (*result)[1] != 'M')
    {
        return 1;
    }
    std::size_t white = 0;
    for (std::size_t i = 54; i + 3 < result->size(); i += 4) {
        if ((*result)[i] == 255 && (*result)[i + 1] == 255 &&
            (*result)[i + 2] == 255)
        {
            ++white;
        }
    }
    return white >= 1000 ? 0 : 1;
}
