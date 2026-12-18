#include "../subtitle_rasterizer.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace zenny::core
{
namespace
{
std::wstring utf8ToWide(const std::string &text)
{
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) {
        return {};
    }
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        result.data(), size);
    return result;
}
} // namespace

bool drawSubtitleOverlay(std::uint8_t *rgba, int width, int height,
                         const std::string &text)
{
    if (!rgba || width <= 0 || height <= 0 || text.empty()) {
        return false;
    }
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void *bits = nullptr;
    HBITMAP bitmap =
        CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bitmap || !bits) {
        if (bitmap) {
            DeleteObject(bitmap);
        }
        return false;
    }
    HDC dc = CreateCompatibleDC(nullptr);
    HGDIOBJ oldBitmap = dc ? SelectObject(dc, bitmap) : nullptr;
    if (!dc) {
        DeleteObject(bitmap);
        return false;
    }
    const std::size_t pixelCount =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    auto *dib = static_cast<std::uint8_t *>(bits);
    for (std::size_t i = 0; i < pixelCount; ++i) {
        const std::uint8_t r = rgba[i * 4 + 0];
        const std::uint8_t g = rgba[i * 4 + 1];
        const std::uint8_t b = rgba[i * 4 + 2];
        dib[i * 4 + 0] = b;
        dib[i * 4 + 1] = g;
        dib[i * 4 + 2] = r;
        dib[i * 4 + 3] = 255;
    }

    const std::wstring wide = utf8ToWide(text);
    const int fontHeight = std::clamp(height / 22, 18, 64);
    HFONT font = CreateFontW(-fontHeight, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE,
                             FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                             CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                             DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
    HGDIOBJ oldFont = font ? SelectObject(dc, font) : nullptr;
    SetBkMode(dc, TRANSPARENT);
    const int marginX = width * 5 / 100;
    const RECT baseRect{marginX, height * 74 / 100, width - marginX,
                        height * 96 / 100};
    const int outline = std::max(1, fontHeight / 16);
    for (int dy = -outline; dy <= outline; ++dy) {
        for (int dx = -outline; dx <= outline; ++dx) {
            if (dx == 0 && dy == 0) {
                continue;
            }
            RECT rect = baseRect;
            OffsetRect(&rect, dx, dy);
            SetTextColor(dc, RGB(0, 0, 0));
            DrawTextW(dc, wide.c_str(), -1, &rect,
                      DT_CENTER | DT_BOTTOM | DT_WORDBREAK | DT_NOPREFIX);
        }
    }
    RECT rect = baseRect;
    SetTextColor(dc, RGB(255, 255, 255));
    DrawTextW(dc, wide.c_str(), -1, &rect,
              DT_CENTER | DT_BOTTOM | DT_WORDBREAK | DT_NOPREFIX);
    if (font) {
        SelectObject(dc, oldFont);
        DeleteObject(font);
    }
    GdiFlush();
    for (std::size_t i = 0; i < pixelCount; ++i) {
        rgba[i * 4 + 0] = dib[i * 4 + 2];
        rgba[i * 4 + 1] = dib[i * 4 + 1];
        rgba[i * 4 + 2] = dib[i * 4 + 0];
        rgba[i * 4 + 3] = 255;
    }
    SelectObject(dc, oldBitmap);
    DeleteDC(dc);
    DeleteObject(bitmap);
    return true;
}
} // namespace zenny::core
