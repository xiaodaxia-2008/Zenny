#include "../core/screen_capture.h"
#include <algorithm>
#include <cstring>
#include <memory>
#include <type_traits>
#include <windows.h>

namespace zenny::core
{
std::expected<std::vector<std::uint8_t>, std::string> captureContextWindow()
{
    POINT point{};
    if (!GetCursorPos(&point)) {
        return std::unexpected("cannot get cursor position");
    }
    HWND window = GetAncestor(WindowFromPoint(point), GA_ROOT);
    RECT rect{};
    if (!window || !GetWindowRect(window, &rect)) {
        return std::unexpected("cannot locate window under cursor");
    }
    const int x = std::max<int>(rect.left, GetSystemMetrics(SM_XVIRTUALSCREEN));
    const int y = std::max<int>(rect.top, GetSystemMetrics(SM_YVIRTUALSCREEN));
    const int right =
        std::min<int>(rect.right, GetSystemMetrics(SM_XVIRTUALSCREEN) +
                                      GetSystemMetrics(SM_CXVIRTUALSCREEN));
    const int bottom =
        std::min<int>(rect.bottom, GetSystemMetrics(SM_YVIRTUALSCREEN) +
                                       GetSystemMetrics(SM_CYVIRTUALSCREEN));
    const int width = right - x, height = bottom - y;
    if (width <= 0 || height <= 0 ||
        static_cast<long long>(width) * height > 40000000)
    {
        return std::unexpected("invalid window capture bounds");
    }
    HDC screen = GetDC(nullptr);
    if (!screen) {
        return std::unexpected("cannot open screen device");
    }
    const auto releaseScreen = [](HDC handle) { ReleaseDC(nullptr, handle); };
    const std::unique_ptr<std::remove_pointer_t<HDC>, decltype(releaseScreen)>
        screenGuard(screen, releaseScreen);
    HDC dc = CreateCompatibleDC(screen);
    const auto deleteDc = [](HDC handle) { DeleteDC(handle); };
    const std::unique_ptr<std::remove_pointer_t<HDC>, decltype(deleteDc)>
        dcGuard(dc, deleteDc);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void *pixels = nullptr;
    HBITMAP bitmap = dc ? CreateDIBSection(screen, &info, DIB_RGB_COLORS,
                                           &pixels, nullptr, 0)
                        : nullptr;
    if (!bitmap) {
        return std::unexpected("cannot allocate screenshot");
    }
    const auto deleteBitmap = [](HBITMAP handle) { DeleteObject(handle); };
    const std::unique_ptr<std::remove_pointer_t<HBITMAP>,
                          decltype(deleteBitmap)>
        bitmapGuard(bitmap, deleteBitmap);
    auto old = SelectObject(dc, bitmap);
    if (!old || old == HGDI_ERROR) {
        return std::unexpected("cannot select screenshot bitmap");
    }

    struct RestoreSelection
    {
        HDC dc;
        HGDIOBJ previous;

        ~RestoreSelection()
        {
            SelectObject(dc, previous);
        }
    } restore{dc, old};

    const bool ok = BitBlt(dc, 0, 0, width, height, screen, x, y,
                           SRCCOPY | CAPTUREBLT) != 0;
    if (!ok) {
        return std::unexpected("screen capture failed");
    }
    const auto pixelSize = static_cast<std::size_t>(width) * height * 4;
    BITMAPFILEHEADER file{};
    file.bfType = 0x4d42;
    file.bfOffBits = sizeof(file) + sizeof(info.bmiHeader);
    file.bfSize = static_cast<DWORD>(file.bfOffBits + pixelSize);
    std::vector<std::uint8_t> result(file.bfSize);
    std::memcpy(result.data(), &file, sizeof(file));
    std::memcpy(result.data() + sizeof(file), &info.bmiHeader,
                sizeof(info.bmiHeader));
    std::memcpy(result.data() + file.bfOffBits, pixels, pixelSize);
    return result;
}
} // namespace zenny::core
