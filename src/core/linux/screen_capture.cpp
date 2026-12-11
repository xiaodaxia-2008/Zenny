#include "../screen_capture.h"

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <xcb/xcb.h>

namespace zenny::core
{
namespace
{
template <class T>
using Reply = std::unique_ptr<T, decltype(&std::free)>;
}

std::expected<std::vector<std::uint8_t>, std::string> captureContextWindow()
{
    int screenNumber = 0;
    const std::unique_ptr<xcb_connection_t, decltype(&xcb_disconnect)>
        connection(xcb_connect(nullptr, &screenNumber), &xcb_disconnect);
    if (!connection || xcb_connection_has_error(connection.get())) {
        return std::unexpected("cannot open X11 display");
    }
    auto screens = xcb_setup_roots_iterator(xcb_get_setup(connection.get()));
    for (int i = 0; i < screenNumber && screens.rem; ++i) {
        xcb_screen_next(&screens);
    }
    if (!screens.rem) {
        return std::unexpected("cannot find X11 screen");
    }
    const auto *screen = screens.data;
    const Reply<xcb_query_pointer_reply_t> pointer(
        xcb_query_pointer_reply(
            connection.get(), xcb_query_pointer(connection.get(), screen->root),
            nullptr),
        &std::free);
    if (!pointer || pointer->child == XCB_NONE) {
        return std::unexpected("cannot locate window under cursor");
    }
    const Reply<xcb_get_geometry_reply_t> geometry(
        xcb_get_geometry_reply(
            connection.get(),
            xcb_get_geometry(connection.get(), pointer->child), nullptr),
        &std::free);
    const Reply<xcb_translate_coordinates_reply_t> position(
        xcb_translate_coordinates_reply(
            connection.get(),
            xcb_translate_coordinates(connection.get(), pointer->child,
                                      screen->root, 0, 0),
            nullptr),
        &std::free);
    if (!geometry || !position) {
        return std::unexpected("cannot read window bounds");
    }
    const int x = std::max<int>(0, position->dst_x);
    const int y = std::max<int>(0, position->dst_y);
    const int right = std::min<int>(screen->width_in_pixels,
                                    position->dst_x + geometry->width);
    const int bottom = std::min<int>(screen->height_in_pixels,
                                     position->dst_y + geometry->height);
    const int width = right - x, height = bottom - y;
    if (width <= 0 || height <= 0 ||
        static_cast<long long>(width) * height > 40000000)
    {
        return std::unexpected("invalid window capture bounds");
    }
    xcb_generic_error_t *error = nullptr;
    Reply<xcb_get_image_reply_t> image(
        xcb_get_image_reply(
            connection.get(),
            xcb_get_image(connection.get(), XCB_IMAGE_FORMAT_Z_PIXMAP,
                          screen->root, x, y, width, height, ~0U),
            &error),
        &std::free);
    std::free(error);
    if (!image) {
        error = nullptr;
        image.reset(xcb_get_image_reply(
            connection.get(),
            xcb_get_image(connection.get(), XCB_IMAGE_FORMAT_Z_PIXMAP,
                          pointer->child, x - position->dst_x,
                          y - position->dst_y, width, height, ~0U),
            &error));
        std::free(error);
    }
    if (!image) {
        return std::unexpected("X11 screen capture failed");
    }
    const auto *setup = xcb_get_setup(connection.get());
    bool supported = false;
    for (auto it = xcb_setup_pixmap_formats_iterator(setup); it.rem;
         xcb_format_next(&it))
    {
        if (it.data->depth == image->depth && it.data->bits_per_pixel == 32 &&
            it.data->scanline_pad == 32)
        {
            supported = true;
        }
    }
    const auto bytes = static_cast<std::size_t>(width) * height * 4;
    if (!supported || static_cast<std::size_t>(
                          xcb_get_image_data_length(image.get())) < bytes)
    {
        return std::unexpected("unsupported X11 pixel format");
    }
    const xcb_visualtype_t *visual = nullptr;
    for (auto depths = xcb_screen_allowed_depths_iterator(screen); depths.rem;
         xcb_depth_next(&depths))
    {
        for (auto it = xcb_depth_visuals_iterator(depths.data); it.rem;
             xcb_visualtype_next(&it))
        {
            if (it.data->visual_id == image->visual) {
                visual = it.data;
            }
        }
    }
    if (!visual) {
        return std::unexpected("cannot find X11 visual");
    }
    const auto channel = [](std::uint32_t pixel, std::uint32_t mask) {
        if (!mask) {
            return std::uint8_t{0};
        }
        while (!(mask & 1)) {
            mask >>= 1;
            pixel >>= 1;
        }
        return static_cast<std::uint8_t>(
            (static_cast<std::uint64_t>(pixel & mask) * 255 + mask / 2) / mask);
    };
    std::vector<std::uint8_t> bmp(54 + bytes, 0);
    const auto put = [&](std::size_t at, std::uint32_t value, int count) {
        for (int i = 0; i < count; ++i) {
            bmp[at + i] = (value >> (i * 8)) & 255;
        }
    };
    bmp[0] = 'B';
    bmp[1] = 'M';
    put(2, static_cast<std::uint32_t>(bmp.size()), 4);
    put(10, 54, 4);
    put(14, 40, 4);
    put(18, width, 4);
    put(22, static_cast<std::uint32_t>(-height), 4);
    put(26, 1, 2);
    put(28, 32, 2);
    put(34, static_cast<std::uint32_t>(bytes), 4);
    const auto *pixels = xcb_get_image_data(image.get());
    for (std::size_t i = 0; i < bytes; i += 4) {
        std::uint32_t pixel = 0;
        for (int j = 0; j < 4; ++j) {
            const int index =
                setup->image_byte_order == XCB_IMAGE_ORDER_LSB_FIRST ? j
                                                                     : 3 - j;
            pixel |= static_cast<std::uint32_t>(pixels[i + index]) << (j * 8);
        }
        bmp[54 + i] = channel(pixel, visual->blue_mask);
        bmp[55 + i] = channel(pixel, visual->green_mask);
        bmp[56 + i] = channel(pixel, visual->red_mask);
        bmp[57 + i] = 255;
    }
    return bmp;
}

std::expected<std::string, std::string> readContextWindowText()
{
    return std::unexpected("UIA context text is not supported on Linux");
}
} // namespace zenny::core
