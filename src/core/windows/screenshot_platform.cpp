#include "../screenshot.h"

#include "../app_data_dir.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <jpeglib.h>
#include <memory>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <shlobj.h>
#include <shobjidl.h>
#include <string>
#include <type_traits>
#include <vector>
#include <webp/encode.h>
#include <windows.h>
#include <wrl/client.h>

namespace zenny::core
{
namespace
{
std::wstring utf8ToWide(std::string_view text)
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

std::string wideToUtf8(std::wstring_view text)
{
    if (text.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                         static_cast<int>(text.size()), nullptr,
                                         0, nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        result.data(), size, nullptr, nullptr);
    return result;
}

struct HandleDeleter
{
    void operator()(HANDLE handle) const
    {
        if (handle && handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
        }
    }
};

struct GdiObjectDeleter
{
    void operator()(HGDIOBJ object) const
    {
        if (object) {
            DeleteObject(object);
        }
    }
};

struct DeviceContextDeleter
{
    void operator()(HDC dc) const
    {
        if (dc) {
            DeleteDC(dc);
        }
    }
};

std::filesystem::path screenshotDirectory()
{
    PWSTR pictures = nullptr;
    if (SUCCEEDED(
            SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &pictures)) &&
        pictures)
    {
        std::filesystem::path directory =
            std::filesystem::path(pictures) / "ZennyScreenshots";
        CoTaskMemFree(pictures);
        return directory;
    }
    if (pictures) {
        CoTaskMemFree(pictures);
    }
    return appDataDir() / "screenshots";
}

std::string screenshotBaseName()
{
    SYSTEMTIME time{};
    GetLocalTime(&time);
    char name[80]{};
    std::snprintf(name, sizeof(name),
                  "zenny_screenshot_%04u%02u%02u_%02u%02u%02u_%03u", time.wYear,
                  time.wMonth, time.wDay, time.wHour, time.wMinute,
                  time.wSecond, time.wMilliseconds);
    return name;
}

std::expected<void, std::string>
writeImageFile(const std::filesystem::path &path,
               const std::vector<std::uint8_t> &bytes)
{
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        return std::unexpected("cannot open screenshot file for writing");
    }
    output.write(reinterpret_cast<const char *>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    output.close();
    if (!output) {
        return std::unexpected("cannot write screenshot file");
    }
    return {};
}

struct JpegErrorManager
{
    jpeg_error_mgr pub;
    std::jmp_buf jump;
};

void jpegErrorExit(j_common_ptr cinfo)
{
    auto *manager = reinterpret_cast<JpegErrorManager *>(cinfo->err);
    std::longjmp(manager->jump, 1);
}

std::expected<std::vector<std::uint8_t>, std::string>
encodeJpeg(const CapturedImage &image)
{
    if (image.empty() || image.stride < image.width * 4 ||
        image.pixels.size() <
            static_cast<std::size_t>(image.stride) * image.height)
    {
        return std::unexpected("invalid image buffer");
    }
    std::vector<std::uint8_t> rgb(static_cast<std::size_t>(image.width) *
                                  static_cast<std::size_t>(image.height) * 3);
    for (int y = 0; y < image.height; ++y) {
        const auto *src =
            image.pixels.data() + static_cast<std::size_t>(y) * image.stride;
        auto *dst = rgb.data() + static_cast<std::size_t>(y) * image.width * 3;
        for (int x = 0; x < image.width; ++x) {
            dst[x * 3] = src[x * 4 + 2];
            dst[x * 3 + 1] = src[x * 4 + 1];
            dst[x * 3 + 2] = src[x * 4];
        }
    }
    jpeg_compress_struct cinfo{};
    JpegErrorManager jerr{};
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpegErrorExit;
    unsigned char *output = nullptr;
    unsigned long outputSize = 0;
    if (setjmp(jerr.jump) != 0) {
        jpeg_destroy_compress(&cinfo);
        if (output) {
            std::free(output);
        }
        return std::unexpected("JPEG encoding failed");
    }
    jpeg_create_compress(&cinfo);
    jpeg_mem_dest(&cinfo, &output, &outputSize);
    cinfo.image_width = static_cast<JDIMENSION>(image.width);
    cinfo.image_height = static_cast<JDIMENSION>(image.height);
    cinfo.input_components = 3;
    cinfo.in_color_space = JCS_RGB;
    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, 85, TRUE);
    jpeg_start_compress(&cinfo, TRUE);
    while (cinfo.next_scanline < cinfo.image_height) {
        JSAMPROW row =
            rgb.data() + static_cast<std::size_t>(cinfo.next_scanline) *
                             static_cast<std::size_t>(image.width) * 3;
        jpeg_write_scanlines(&cinfo, &row, 1);
    }
    jpeg_finish_compress(&cinfo);
    std::vector<std::uint8_t> bytes(output, output + outputSize);
    jpeg_destroy_compress(&cinfo);
    std::free(output);
    return bytes;
}

std::expected<std::vector<std::uint8_t>, std::string>
encodeScreenshotImage(const CapturedImage &image, ScreenshotFormat format)
{
    if (format == ScreenshotFormat::Png) {
        return encodePng(image);
    }
    if (format == ScreenshotFormat::Jpeg) {
        return encodeJpeg(image);
    }
    if (image.empty() || image.stride < image.width * 4 ||
        image.pixels.size() <
            static_cast<std::size_t>(image.stride) * image.height)
    {
        return std::unexpected("invalid image buffer");
    }
    std::uint8_t *output = nullptr;
    constexpr float kWebpQuality = 80.0f;
    const std::size_t size =
        WebPEncodeBGRA(image.pixels.data(), image.width, image.height,
                       image.stride, kWebpQuality, &output);
    if (size == 0 || !output) {
        if (output) {
            WebPFree(output);
        }
        return std::unexpected("WebP encoding failed");
    }
    std::vector<std::uint8_t> bytes(output, output + size);
    WebPFree(output);
    return bytes;
}
} // namespace

ScreenRect virtualScreenBounds()
{
    return ScreenRect{GetSystemMetrics(SM_XVIRTUALSCREEN),
                      GetSystemMetrics(SM_YVIRTUALSCREEN),
                      GetSystemMetrics(SM_CXVIRTUALSCREEN),
                      GetSystemMetrics(SM_CYVIRTUALSCREEN)};
}

ScreenRect monitorWorkAreaAt(int x, int y)
{
    const POINT point{x, y};
    HMONITOR monitor = MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!monitor || !GetMonitorInfoW(monitor, &info)) {
        return {};
    }
    return ScreenRect{info.rcWork.left, info.rcWork.top,
                       info.rcWork.right - info.rcWork.left,
                       info.rcWork.bottom - info.rcWork.top};
}

ScreenMetrics cursorMonitorMetrics()
{
    ScreenMetrics metrics;
    POINT cursor{};
    if (GetCursorPos(&cursor)) {
        metrics.cursorX = cursor.x;
        metrics.cursorY = cursor.y;
        metrics.cursorValid = true;
    }
    HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (monitor && GetMonitorInfoW(monitor, &info)) {
        metrics.workArea = ScreenRect{info.rcWork.left, info.rcWork.top,
                                      info.rcWork.right - info.rcWork.left,
                                      info.rcWork.bottom - info.rcWork.top};
    }
    else {
        metrics.workArea = virtualScreenBounds();
    }

    using GetDpiForMonitorFn = HRESULT(WINAPI *)(HMONITOR, int, UINT *, UINT *);
    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    if (shcore) {
        auto getDpiForMonitor =
            reinterpret_cast<GetDpiForMonitorFn>(reinterpret_cast<void *>(
                GetProcAddress(shcore, "GetDpiForMonitor")));
        UINT dpiX = 96;
        UINT dpiY = 96;
        if (getDpiForMonitor &&
            SUCCEEDED(getDpiForMonitor(monitor, 0, &dpiX, &dpiY)) && dpiX > 0)
        {
            metrics.scale = static_cast<float>(dpiX) / 96.0f;
        }
        FreeLibrary(shcore);
    }
    if (metrics.scale <= 0.0f) {
        metrics.scale = 1.0f;
    }
    return metrics;
}

std::expected<CapturedImage, std::string> captureVirtualScreen()
{
    const ScreenRect bounds = virtualScreenBounds();
    if (bounds.width <= 0 || bounds.height <= 0) {
        return std::unexpected("cannot determine virtual screen bounds");
    }
    return captureScreenRegion(bounds.x, bounds.y, bounds.width, bounds.height);
}

std::expected<CapturedImage, std::string>
captureScreenRegion(int x, int y, int width, int height)
{
    if (width <= 0 || height <= 0) {
        return std::unexpected("invalid capture region");
    }
    if (static_cast<long long>(width) * height > 80000000LL) {
        return std::unexpected("capture region is too large");
    }
    const int originX = x;
    const int originY = y;

    HDC screen = GetDC(nullptr);
    if (!screen) {
        return std::unexpected("cannot open screen device context");
    }

    struct ScreenRelease
    {
        HDC dc;

        ~ScreenRelease()
        {
            ReleaseDC(nullptr, dc);
        }
    } screenRelease{screen};

    // Memory DC cannot be created without a compatible DC; CreateCompatibleDC
    // works with the screen DC directly.
    std::unique_ptr<std::remove_pointer_t<HDC>, DeviceContextDeleter> memory(
        CreateCompatibleDC(screen));
    if (!memory) {
        return std::unexpected("cannot create memory device context");
    }

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    void *bits = nullptr;
    std::unique_ptr<std::remove_pointer_t<HBITMAP>, GdiObjectDeleter> bitmap(
        CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0));
    if (!bitmap || !bits) {
        return std::unexpected("cannot allocate screenshot bitmap");
    }
    HGDIOBJ previous = SelectObject(memory.get(), bitmap.get());
    if (!previous || previous == HGDI_ERROR) {
        return std::unexpected("cannot select screenshot bitmap");
    }

    struct SelectionRestore
    {
        HDC dc;
        HGDIOBJ object;

        ~SelectionRestore()
        {
            SelectObject(dc, object);
        }
    } restore{memory.get(), previous};

    if (!BitBlt(memory.get(), 0, 0, width, height, screen, originX, originY,
                SRCCOPY | CAPTUREBLT))
    {
        return std::unexpected("screen capture failed");
    }

    CapturedImage image;
    image.width = width;
    image.height = height;
    image.stride = width * 4;
    image.originX = originX;
    image.originY = originY;
    image.pixels.resize(static_cast<std::size_t>(image.stride) * height);
    std::memcpy(image.pixels.data(), bits, image.pixels.size());
    // Many 32-bit screen pixels carry an undefined alpha byte; make it opaque.
    for (std::size_t i = 3; i < image.pixels.size(); i += 4) {
        image.pixels[i] = 255;
    }
    return image;
}

std::expected<void, std::string> setClipboardImage(const CapturedImage &image)
{
    if (image.empty() || image.stride < image.width * 4) {
        return std::unexpected("invalid image for clipboard");
    }
    auto png = encodePng(image);
    if (!png) {
        return std::unexpected(png.error());
    }

    const std::size_t pixelBytes =
        static_cast<std::size_t>(image.width) * image.height * 4;
    BITMAPINFOHEADER header{};
    header.biSize = sizeof(BITMAPINFOHEADER);
    header.biWidth = image.width;
    header.biHeight = image.height;
    header.biPlanes = 1;
    header.biBitCount = 32;
    header.biCompression = BI_RGB;
    header.biSizeImage = static_cast<DWORD>(pixelBytes);

    HGLOBAL dib =
        GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + pixelBytes);
    if (!dib) {
        return std::unexpected("cannot allocate clipboard image");
    }
    auto *dibBytes = static_cast<std::uint8_t *>(GlobalLock(dib));
    if (!dibBytes) {
        GlobalFree(dib);
        return std::unexpected("cannot lock clipboard image");
    }
    std::memcpy(dibBytes, &header, sizeof(header));
    auto *dstPixels = dibBytes + sizeof(header);
    for (int row = 0; row < image.height; ++row) {
        const auto *src =
            image.pixels.data() +
            static_cast<std::size_t>(image.height - 1 - row) * image.stride;
        std::memcpy(dstPixels + static_cast<std::size_t>(row) * image.width * 4,
                    src, static_cast<std::size_t>(image.width) * 4);
    }
    GlobalUnlock(dib);

    HGLOBAL pngData = GlobalAlloc(GMEM_MOVEABLE, png->size());
    if (!pngData) {
        GlobalFree(dib);
        return std::unexpected("cannot allocate clipboard PNG");
    }
    auto *pngBytes = static_cast<std::uint8_t *>(GlobalLock(pngData));
    if (!pngBytes) {
        GlobalFree(pngData);
        GlobalFree(dib);
        return std::unexpected("cannot lock clipboard PNG");
    }
    std::memcpy(pngBytes, png->data(), png->size());
    GlobalUnlock(pngData);

    bool opened = false;
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (OpenClipboard(nullptr)) {
            opened = true;
            break;
        }
        Sleep(10);
    }
    if (!opened) {
        GlobalFree(pngData);
        GlobalFree(dib);
        return std::unexpected("clipboard is busy");
    }
    EmptyClipboard();
    bool ok = SetClipboardData(CF_DIB, dib) != nullptr;
    if (ok) {
        dib = nullptr;
    }
    const UINT pngFormat = RegisterClipboardFormatW(L"PNG");
    if (pngFormat != 0 && SetClipboardData(pngFormat, pngData)) {
        pngData = nullptr;
        ok = true;
    }
    CloseClipboard();
    if (pngData) {
        GlobalFree(pngData);
    }
    if (dib) {
        GlobalFree(dib);
    }
    if (!ok) {
        return std::unexpected("cannot write image to clipboard");
    }
    return {};
}

std::expected<void, std::string> setClipboardText(std::string_view utf8)
{
    const std::wstring wide = utf8ToWide(utf8);
    const std::size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
    HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!data) {
        return std::unexpected("cannot allocate clipboard text");
    }
    auto *target = static_cast<wchar_t *>(GlobalLock(data));
    if (!target) {
        GlobalFree(data);
        return std::unexpected("cannot lock clipboard text");
    }
    std::memcpy(target, wide.c_str(), bytes);
    GlobalUnlock(data);

    bool opened = false;
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (OpenClipboard(nullptr)) {
            opened = true;
            break;
        }
        Sleep(10);
    }
    if (!opened) {
        GlobalFree(data);
        return std::unexpected("clipboard is busy");
    }
    EmptyClipboard();
    const bool ok = SetClipboardData(CF_UNICODETEXT, data) != nullptr;
    CloseClipboard();
    if (!ok) {
        GlobalFree(data);
        return std::unexpected("cannot write text to clipboard");
    }
    return {};
}

std::expected<std::filesystem::path, std::string>
saveScreenshotPng(const CapturedImage &image)
{
    auto png = encodePng(image);
    if (!png) {
        return std::unexpected(png.error());
    }
    const auto directory = screenshotDirectory();
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec) {
        return std::unexpected("cannot create screenshot directory: " +
                               ec.message());
    }
    const std::string baseName = screenshotBaseName();
    std::filesystem::path path = directory / (baseName + ".png");
    int suffix = 1;
    while (std::filesystem::exists(path, ec)) {
        path = directory / (baseName + "_" + std::to_string(suffix++) + ".png");
    }
    if (auto written = writeImageFile(path, *png); !written) {
        return std::unexpected(written.error());
    }
    return path;
}

std::expected<std::optional<std::filesystem::path>, std::string>
saveScreenshotWithDialog(const CapturedImage &image, ScreenshotFormat format,
                         std::string_view dialogTitle)
{
    const HRESULT initResult = CoInitializeEx(
        nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool shouldUninitialize = SUCCEEDED(initResult);

    struct ComGuard
    {
        bool active = false;

        ~ComGuard()
        {
            if (active) {
                CoUninitialize();
            }
        }
    } comGuard{shouldUninitialize};

    Microsoft::WRL::ComPtr<IFileSaveDialog> dialog;
    HRESULT hr = CoCreateInstance(CLSID_FileSaveDialog, nullptr,
                                  CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (FAILED(hr) || !dialog) {
        return std::unexpected("cannot create save dialog");
    }
    DWORD options = 0;
    if (SUCCEEDED(dialog->GetOptions(&options))) {
        dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
                           FOS_OVERWRITEPROMPT | FOS_NOCHANGEDIR);
    }
    if (!dialogTitle.empty()) {
        dialog->SetTitle(utf8ToWide(dialogTitle).c_str());
    }
    const auto directory = screenshotDirectory();
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (!ec) {
        Microsoft::WRL::ComPtr<IShellItem> folder;
        if (SUCCEEDED(SHCreateItemFromParsingName(directory.c_str(), nullptr,
                                                  IID_PPV_ARGS(&folder))) &&
            folder)
        {
            dialog->SetFolder(folder.Get());
        }
    }
    const std::wstring preferredExtension =
        format == ScreenshotFormat::Png    ? L"png"
        : format == ScreenshotFormat::Jpeg ? L"jpg"
                                           : L"webp";
    const std::string preferredExtensionUtf8 =
        format == ScreenshotFormat::Png    ? ".png"
        : format == ScreenshotFormat::Jpeg ? ".jpg"
                                           : ".webp";
    const std::wstring suggested =
        utf8ToWide(screenshotBaseName() + preferredExtensionUtf8);
    dialog->SetFileName(suggested.c_str());
    dialog->SetDefaultExtension(preferredExtension.c_str());
    const COMDLG_FILTERSPEC pngType{L"PNG (*.png)", L"*.png"};
    const COMDLG_FILTERSPEC webpType{L"WebP (*.webp)", L"*.webp"};
    const COMDLG_FILTERSPEC jpegType{L"JPEG (*.jpg)", L"*.jpg"};
    std::array<COMDLG_FILTERSPEC, 3> fileTypes{};
    std::size_t filterIndex = 0;
    const auto addFilter = [&](const COMDLG_FILTERSPEC &filter) {
        fileTypes[filterIndex++] = filter;
    };
    if (format == ScreenshotFormat::Png) {
        addFilter(pngType);
        addFilter(webpType);
        addFilter(jpegType);
    }
    else if (format == ScreenshotFormat::Jpeg) {
        addFilter(jpegType);
        addFilter(webpType);
        addFilter(pngType);
    }
    else {
        addFilter(webpType);
        addFilter(jpegType);
        addFilter(pngType);
    }
    dialog->SetFileTypes(static_cast<UINT>(fileTypes.size()), fileTypes.data());
    dialog->SetFileTypeIndex(1);

    HWND owner = GetActiveWindow();
    if (!owner) {
        const HWND foreground = GetForegroundWindow();
        DWORD processId = 0;
        if (foreground) {
            GetWindowThreadProcessId(foreground, &processId);
        }
        if (processId == GetCurrentProcessId()) {
            owner = foreground;
        }
    }
    hr = dialog->Show(owner);
    if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        return std::optional<std::filesystem::path>{};
    }
    if (FAILED(hr)) {
        return std::unexpected("save dialog failed");
    }
    Microsoft::WRL::ComPtr<IShellItem> result;
    hr = dialog->GetResult(&result);
    if (FAILED(hr) || !result) {
        return std::unexpected("save dialog returned no file");
    }
    PWSTR pathText = nullptr;
    hr = result->GetDisplayName(SIGDN_FILESYSPATH, &pathText);
    if (FAILED(hr) || !pathText) {
        return std::unexpected("save dialog returned no path");
    }
    std::filesystem::path path(pathText);
    CoTaskMemFree(pathText);
    std::string extension = path.extension().string();
    std::transform(
        extension.begin(), extension.end(), extension.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    ScreenshotFormat actualFormat = format;
    if (extension == ".png") {
        actualFormat = ScreenshotFormat::Png;
    }
    else if (extension == ".webp") {
        actualFormat = ScreenshotFormat::WebP;
    }
    else if (extension == ".jpg" || extension == ".jpeg") {
        actualFormat = ScreenshotFormat::Jpeg;
    }
    else {
        path.replace_extension(preferredExtensionUtf8);
        actualFormat = format;
    }
    auto encoded = encodeScreenshotImage(image, actualFormat);
    if (!encoded) {
        return std::unexpected(encoded.error());
    }
    if (auto written = writeImageFile(path, *encoded); !written) {
        return std::unexpected(written.error());
    }
    return std::optional<std::filesystem::path>{std::move(path)};
}

bool escapeKeyDown()
{
    // High bit: currently held; low bit: pressed since the previous query.
    return (GetAsyncKeyState(VK_ESCAPE) & 0x8001) != 0;
}
} // namespace zenny::core
