#include "../screenshot.h"

namespace zenny::core
{
ScreenRect virtualScreenBounds()
{
    return {};
}

ScreenRect monitorWorkAreaAt(int, int)
{
    return {};
}

ScreenMetrics cursorMonitorMetrics()
{
    return {};
}

std::expected<CapturedImage, std::string> captureVirtualScreen()
{
    return std::unexpected(
        "screenshot capture is not supported on this platform");
}

std::expected<CapturedImage, std::string> captureScreenRegion(int, int, int,
                                                              int)
{
    return std::unexpected(
        "screenshot capture is not supported on this platform");
}

std::expected<void, std::string> setClipboardImage(const CapturedImage &)
{
    return std::unexpected("image clipboard is not supported on this platform");
}

std::expected<void, std::string> setClipboardText(std::string_view)
{
    return std::unexpected("clipboard is not supported on this platform");
}

std::expected<std::filesystem::path, std::string>
saveScreenshotPng(const CapturedImage &)
{
    return std::unexpected(
        "screenshot saving is not supported on this platform");
}

std::expected<std::optional<std::filesystem::path>, std::string>
saveScreenshotWithDialog(const CapturedImage &, ScreenshotFormat,
                         std::string_view)
{
    return std::unexpected(
        "screenshot saving is not supported on this platform");
}

bool escapeKeyDown()
{
    return false;
}
} // namespace zenny::core
