#include "frame_overlay.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string_view>

namespace zenny::core
{
namespace
{
struct Glyph
{
    char ch;
    const char *rows;
};

constexpr Glyph kGlyphs[] = {
    {'A', ".###."
          "#...#"
          "#...#"
          "#####"
          "#...#"
          "#...#"
          "#...#"},
    {'B', "####."
          "#...#"
          "#...#"
          "####."
          "#...#"
          "#...#"
          "####."},
    {'C', ".###."
          "#...#"
          "#...."
          "#...."
          "#...."
          "#...#"
          ".###."},
    {'D', "####."
          "#...#"
          "#...#"
          "#...#"
          "#...#"
          "#...#"
          "####."},
    {'E', "#####"
          "#...."
          "#...."
          "####."
          "#...."
          "#...."
          "#####"},
    {'F', "#####"
          "#...."
          "#...."
          "####."
          "#...."
          "#...."
          "#...."},
    {'G', ".###."
          "#...#"
          "#...."
          "#.###"
          "#...#"
          "#...#"
          ".###."},
    {'H', "#...#"
          "#...#"
          "#...#"
          "#####"
          "#...#"
          "#...#"
          "#...#"},
    {'I', "#####"
          "..#.."
          "..#.."
          "..#.."
          "..#.."
          "..#.."
          "#####"},
    {'J', "..###"
          "...#."
          "...#."
          "...#."
          "...#."
          "#..#."
          ".##.."},
    {'K', "#...#"
          "#..#."
          "#.#.."
          "##..."
          "#.#.."
          "#..#."
          "#...#"},
    {'L', "#...."
          "#...."
          "#...."
          "#...."
          "#...."
          "#...."
          "#####"},
    {'M', "#...#"
          "##.##"
          "#.#.#"
          "#.#.#"
          "#...#"
          "#...#"
          "#...#"},
    {'N', "#...#"
          "##..#"
          "#.#.#"
          "#..##"
          "#...#"
          "#...#"
          "#...#"},
    {'O', ".###."
          "#...#"
          "#...#"
          "#...#"
          "#...#"
          "#...#"
          ".###."},
    {'P', "####."
          "#...#"
          "#...#"
          "####."
          "#...."
          "#...."
          "#...."},
    {'Q', ".###."
          "#...#"
          "#...#"
          "#...#"
          "#.#.#"
          "#..#."
          ".##.#"},
    {'R', "####."
          "#...#"
          "#...#"
          "####."
          "#.#.."
          "#..#."
          "#...#"},
    {'S', ".####"
          "#...."
          "#...."
          ".###."
          "....#"
          "....#"
          "####."},
    {'T', "#####"
          "..#.."
          "..#.."
          "..#.."
          "..#.."
          "..#.."
          "..#.."},
    {'U', "#...#"
          "#...#"
          "#...#"
          "#...#"
          "#...#"
          "#...#"
          ".###."},
    {'V', "#...#"
          "#...#"
          "#...#"
          "#...#"
          "#...#"
          ".#.#."
          "..#.."},
    {'W', "#...#"
          "#...#"
          "#...#"
          "#.#.#"
          "#.#.#"
          "#.#.#"
          ".#.#."},
    {'X', "#...#"
          "#...#"
          ".#.#."
          "..#.."
          ".#.#."
          "#...#"
          "#...#"},
    {'Y', "#...#"
          "#...#"
          ".#.#."
          "..#.."
          "..#.."
          "..#.."
          "..#.."},
    {'Z', "#####"
          "....#"
          "...#."
          "..#.."
          ".#..."
          "#...."
          "#####"},
    {'0', ".###."
          "#...#"
          "#..##"
          "#.#.#"
          "##..#"
          "#...#"
          ".###."},
    {'1', "..#.."
          ".##.."
          "..#.."
          "..#.."
          "..#.."
          "..#.."
          ".###."},
    {'2', ".###."
          "#...#"
          "....#"
          "...#."
          "..#.."
          ".#..."
          "#####"},
    {'3', "#####"
          "...#."
          "..#.."
          "...#."
          "....#"
          "#...#"
          ".###."},
    {'4', "...#."
          "..##."
          ".#.#."
          "#..#."
          "#####"
          "...#."
          "...#."},
    {'5', "#####"
          "#...."
          "####."
          "....#"
          "....#"
          "#...#"
          ".###."},
    {'6', "..##."
          ".#..."
          "#...."
          "####."
          "#...#"
          "#...#"
          ".###."},
    {'7', "#####"
          "....#"
          "...#."
          "..#.."
          ".#..."
          ".#..."
          ".#..."},
    {'8', ".###."
          "#...#"
          "#...#"
          ".###."
          "#...#"
          "#...#"
          ".###."},
    {'9', ".###."
          "#...#"
          "#...#"
          ".####"
          "....#"
          "...#."
          ".##.."},
    {'+', "....."
          "..#.."
          "..#.."
          "#####"
          "..#.."
          "..#.."
          "....."},
    {'-', "....."
          "....."
          "....."
          "#####"
          "....."
          "....."
          "....."},
    {'.', "....."
          "....."
          "....."
          "....."
          "....."
          ".##.."
          ".##.."},
    {',', "....."
          "....."
          "....."
          "....."
          ".##.."
          ".##.."
          ".#..."},
    {'/', "....#"
          "....#"
          "...#."
          "..#.."
          ".#..."
          "#...."
          "#...."},
    {'\\', "#...."
           "#...."
           ".#..."
           "..#.."
           "...#."
           "....#"
           "....#"},
    {'=', "....."
          "....."
          "#####"
          "....."
          "#####"
          "....."
          "....."},
    {';', "....."
          ".##.."
          ".##.."
          "....."
          ".##.."
          ".##.."
          ".#..."},
    {'[', ".###."
          ".#..."
          ".#..."
          ".#..."
          ".#..."
          ".#..."
          ".###."},
    {']', ".###."
          "...#."
          "...#."
          "...#."
          "...#."
          "...#."
          ".###."},
    {'\'', "..#.."
           "..#.."
           ".#..."
           "....."
           "....."
           "....."
           "....."},
    {'`', ".#..."
          "..#.."
          "....."
          "....."
          "....."
          "....."
          "....."},
    {'_', "....."
          "....."
          "....."
          "....."
          "....."
          "....."
          "#####"},
    {'?', ".###."
          "#...#"
          "....#"
          "...#."
          "..#.."
          "....."
          "..#.."},
};

const Glyph *findGlyph(char ch)
{
    const char upper =
        static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    for (const auto &glyph : kGlyphs) {
        if (glyph.ch == upper) {
            return &glyph;
        }
    }
    return nullptr;
}

void blendPixel(std::uint8_t *pixels, int width, int height, int stride, int x,
                int y, std::uint8_t b, std::uint8_t g, std::uint8_t r,
                float alpha)
{
    if (x < 0 || y < 0 || x >= width || y >= height || alpha <= 0.0f) {
        return;
    }
    const float a = std::clamp(alpha, 0.0f, 1.0f);
    auto *pixel = pixels + static_cast<std::size_t>(y) * stride +
                  static_cast<std::size_t>(x) * 4;
    const auto mix = [a](std::uint8_t dst, std::uint8_t src) {
        return static_cast<std::uint8_t>(
            std::lround(static_cast<float>(dst) * (1.0f - a) +
                        static_cast<float>(src) * a));
    };
    pixel[0] = mix(pixel[0], b);
    pixel[1] = mix(pixel[1], g);
    pixel[2] = mix(pixel[2], r);
    pixel[3] = 255;
}

void fillRect(std::uint8_t *pixels, int width, int height, int stride, float x0,
              float y0, float x1, float y1, std::uint8_t b, std::uint8_t g,
              std::uint8_t r, float alpha)
{
    const int left = std::max(0, static_cast<int>(std::floor(x0)));
    const int top = std::max(0, static_cast<int>(std::floor(y0)));
    const int right = std::min(width, static_cast<int>(std::ceil(x1)));
    const int bottom = std::min(height, static_cast<int>(std::ceil(y1)));
    for (int y = top; y < bottom; ++y) {
        for (int x = left; x < right; ++x) {
            blendPixel(pixels, width, height, stride, x, y, b, g, r, alpha);
        }
    }
}

void fillCircle(std::uint8_t *pixels, int width, int height, int stride,
                float cx, float cy, float radius, std::uint8_t b,
                std::uint8_t g, std::uint8_t r, float alpha)
{
    if (radius <= 0.0f) {
        return;
    }
    const int left = std::max(0, static_cast<int>(std::floor(cx - radius)));
    const int top = std::max(0, static_cast<int>(std::floor(cy - radius)));
    const int right =
        std::min(width, static_cast<int>(std::ceil(cx + radius)) + 1);
    const int bottom =
        std::min(height, static_cast<int>(std::ceil(cy + radius)) + 1);
    const float radiusSq = radius * radius;
    for (int y = top; y < bottom; ++y) {
        const float dy = static_cast<float>(y) + 0.5f - cy;
        for (int x = left; x < right; ++x) {
            const float dx = static_cast<float>(x) + 0.5f - cx;
            if (dx * dx + dy * dy <= radiusSq) {
                blendPixel(pixels, width, height, stride, x, y, b, g, r, alpha);
            }
        }
    }
}

void fillRoundedRect(std::uint8_t *pixels, int width, int height, int stride,
                     float x0, float y0, float x1, float y1, float radius,
                     std::uint8_t b, std::uint8_t g, std::uint8_t r,
                     float alpha)
{
    fillRect(pixels, width, height, stride, x0 + radius, y0, x1 - radius, y1, b,
             g, r, alpha);
    fillRect(pixels, width, height, stride, x0, y0 + radius, x1, y1 - radius, b,
             g, r, alpha);
    fillCircle(pixels, width, height, stride, x0 + radius, y0 + radius, radius,
               b, g, r, alpha);
    fillCircle(pixels, width, height, stride, x1 - radius, y0 + radius, radius,
               b, g, r, alpha);
    fillCircle(pixels, width, height, stride, x0 + radius, y1 - radius, radius,
               b, g, r, alpha);
    fillCircle(pixels, width, height, stride, x1 - radius, y1 - radius, radius,
               b, g, r, alpha);
}

int textWidth(std::string_view text, int scale)
{
    int width = 0;
    for (char ch : text) {
        width += ch == ' ' ? 4 * scale : 6 * scale;
    }
    return width > 0 ? width - scale : 0;
}

void drawText(std::uint8_t *pixels, int width, int height, int stride, float x,
              float y, std::string_view text, int scale, std::uint8_t b,
              std::uint8_t g, std::uint8_t r, float alpha)
{
    if (alpha <= 0.0f) {
        return;
    }
    float cursor = x;
    for (char ch : text) {
        if (ch == ' ') {
            cursor += 4.0f * scale;
            continue;
        }
        const Glyph *glyph = findGlyph(ch);
        if (!glyph) {
            glyph = findGlyph('?');
        }
        if (glyph) {
            for (int row = 0; row < 7; ++row) {
                for (int col = 0; col < 5; ++col) {
                    if (glyph->rows[row * 5 + col] == '#') {
                        fillRect(pixels, width, height, stride,
                                 cursor + col * scale, y + row * scale,
                                 cursor + (col + 1) * scale,
                                 y + (row + 1) * scale, b, g, r, alpha);
                    }
                }
            }
        }
        cursor += 6.0f * scale;
    }
}
} // namespace

void drawFrameOverlay(std::uint8_t *pixels, int width, int height, int stride,
                      const FrameOverlayOptions &options)
{
    if (!pixels || width <= 0 || height <= 0 || stride < width * 4) {
        return;
    }
    if (options.mouseHighlight && options.cursorValid) {
        const float cx = options.cursorX;
        const float cy = options.cursorY;
        const float radius =
            std::clamp(std::min(width, height) / 40.0f, 8.0f, 32.0f);
        fillCircle(pixels, width, height, stride, cx, cy, radius * 1.8f, 60,
                   210, 255, 0.18f);
        fillCircle(pixels, width, height, stride, cx, cy, radius, 50, 200, 255,
                   0.38f);
        fillCircle(pixels, width, height, stride, cx, cy, radius * 0.55f, 120,
                   235, 255, 0.9f);
        fillCircle(pixels, width, height, stride, cx, cy, radius * 0.25f, 255,
                   255, 255, 0.95f);
        if (options.clickPulse > 0.0f) {
            const float pulseRadius =
                radius * (1.2f + 1.0f * (1.0f - options.clickPulse));
            fillCircle(pixels, width, height, stride, cx, cy, pulseRadius, 70,
                       80, 255, 0.4f * options.clickPulse);
        }
    }
    if (options.keyboardDisplay && !options.keys.empty()) {
        const int scale = std::clamp(height / 300, 1, 4);
        const int space = 4 * scale;
        const int maxWidth = std::max(120, width * 3 / 4);
        std::size_t start = options.keys.size() - 1;
        while (start > 0) {
            int total = 0;
            for (std::size_t i = start - 1; i < options.keys.size(); ++i) {
                if (i > start - 1) {
                    total += space;
                }
                total += textWidth(options.keys[i].text, scale);
            }
            if (total > maxWidth) {
                break;
            }
            --start;
        }
        int totalWidth = 0;
        for (std::size_t i = start; i < options.keys.size(); ++i) {
            if (i > start) {
                totalWidth += space;
            }
            totalWidth += textWidth(options.keys[i].text, scale);
        }
        const float paddingX = 5.0f * scale;
        const float paddingY = 4.0f * scale;
        const float panelWidth = totalWidth + paddingX * 2.0f;
        const float panelHeight = 7.0f * scale + paddingY * 2.0f;
        const float margin = 12.0f;
        const float x1 =
            std::max(margin + panelWidth, static_cast<float>(width) - margin);
        const float y1 =
            std::max(margin + panelHeight, static_cast<float>(height) - margin);
        const float x0 = x1 - panelWidth;
        const float y0 = y1 - panelHeight;
        fillRoundedRect(pixels, width, height, stride, x0, y0, x1, y1,
                        4.0f * scale, 20, 20, 24, 0.72f);
        float cursor = x0 + paddingX;
        const float textY = y0 + paddingY;
        for (std::size_t i = start; i < options.keys.size(); ++i) {
            const float opacity =
                std::clamp(options.keys[i].opacity, 0.0f, 1.0f);
            drawText(pixels, width, height, stride, cursor, textY,
                     options.keys[i].text, scale, 255, 255, 255, opacity);
            cursor += static_cast<float>(
                textWidth(options.keys[i].text, scale) + space);
        }
    }
}
} // namespace zenny::core
