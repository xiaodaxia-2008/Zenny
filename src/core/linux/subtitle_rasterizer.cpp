#include "../subtitle_rasterizer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>

namespace zenny::core
{
bool drawSubtitleOverlay(std::uint8_t *rgba, int width, int height,
                         const std::string &text)
{
    if (!rgba || width <= 0 || height <= 0 || text.empty()) {
        return false;
    }
    cairo_surface_t *surface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surface);
        return false;
    }
    cairo_t *cr = cairo_create(surface);
    const std::size_t pixelCount =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    auto *data = cairo_image_surface_get_data(surface);
    const int stride = cairo_image_surface_get_stride(surface);
    for (int y = 0; y < height; ++y) {
        auto *row = data + static_cast<std::size_t>(y) * stride;
        for (int x = 0; x < width; ++x) {
            const std::size_t index = static_cast<std::size_t>(y) * width + x;
            row[x * 4 + 0] = rgba[index * 4 + 2];
            row[x * 4 + 1] = rgba[index * 4 + 1];
            row[x * 4 + 2] = rgba[index * 4 + 0];
            row[x * 4 + 3] = 255;
        }
    }
    cairo_surface_mark_dirty(surface);

    PangoLayout *layout = pango_cairo_create_layout(cr);
    const int fontSize = std::clamp(height / 22, 18, 64);
    PangoFontDescription *font = pango_font_description_new();
    pango_font_description_set_family(font, "Sans");
    pango_font_description_set_weight(font, PANGO_WEIGHT_SEMIBOLD);
    pango_font_description_set_absolute_size(font, fontSize * PANGO_SCALE);
    pango_layout_set_font_description(layout, font);
    pango_layout_set_text(layout, text.c_str(), -1);
    pango_layout_set_width(layout,
                           std::max(1, width - width * 10 / 100) * PANGO_SCALE);
    pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
    pango_font_description_free(font);

    int textWidth = 0;
    int textHeight = 0;
    pango_layout_get_pixel_size(layout, &textWidth, &textHeight);
    const double x = (width - textWidth) / 2.0;
    const double y = height * 0.96 - textHeight;
    const int outline = std::max(1, fontSize / 16);

    auto drawAt = [&](double ox, double oy, double r, double g, double b) {
        cairo_set_source_rgb(cr, r, g, b);
        cairo_move_to(cr, x + ox, y + oy);
        pango_cairo_show_layout(cr, layout);
    };
    for (int dy = -outline; dy <= outline; ++dy) {
        for (int dx = -outline; dx <= outline; ++dx) {
            if (dx != 0 || dy != 0) {
                drawAt(dx, dy, 0.0, 0.0, 0.0);
            }
        }
    }
    drawAt(0.0, 0.0, 1.0, 1.0, 1.0);

    g_object_unref(layout);
    cairo_destroy(cr);
    for (int y = 0; y < height; ++y) {
        const auto *row = data + static_cast<std::size_t>(y) * stride;
        for (int x = 0; x < width; ++x) {
            const std::size_t index = static_cast<std::size_t>(y) * width + x;
            rgba[index * 4 + 0] = row[x * 4 + 2];
            rgba[index * 4 + 1] = row[x * 4 + 1];
            rgba[index * 4 + 2] = row[x * 4 + 0];
            rgba[index * 4 + 3] = 255;
        }
    }
    (void)pixelCount;
    cairo_surface_destroy(surface);
    return true;
}
} // namespace zenny::core
