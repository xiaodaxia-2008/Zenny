#pragma once

#include "video_encoder.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zenny::core
{
struct CapturedImage
{
    int width = 0;
    int height = 0;
    int stride = 0;
    // Top-left origin, BGRA, one byte per channel.
    std::vector<std::uint8_t> pixels;
    // Virtual-screen origin of the captured area in physical pixels.
    int originX = 0;
    int originY = 0;

    bool empty() const
    {
        return width <= 0 || height <= 0 || pixels.empty();
    }
};

struct ScreenshotOcrRegion
{
    std::string text;
    float x = 0;
    float y = 0;
    float width = 0;
    float height = 0;
};

struct ScreenshotOcrResult
{
    std::string text;
    std::vector<ScreenshotOcrRegion> regions;
};

struct ScreenRect
{
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

struct ScreenMetrics
{
    ScreenRect workArea;
    // Pixels per logical pixel of the monitor (1.0 at 96 DPI).
    float scale = 1.0f;
    int cursorX = 0;
    int cursorY = 0;
    bool cursorValid = false;
};

// Bounds of the virtual desktop in physical pixels.
ScreenRect virtualScreenBounds();
// Work area of the monitor containing the given virtual-screen point, in
// physical pixels. Returns an empty rect when unavailable.
ScreenRect monitorWorkAreaAt(int x, int y);

enum class ScreenshotFormat
{
    WebP,
    Png,
    Jpeg,
};
// Work area and scale of the monitor under the pointer.
ScreenMetrics cursorMonitorMetrics();
// True when the Escape key is currently held or was pressed since the
// previous query, read from the global keyboard state.
bool escapeKeyDown();

// Captures every monitor of the virtual desktop into one BGRA image.
std::expected<CapturedImage, std::string> captureVirtualScreen();
// Captures one rectangle in absolute virtual-screen physical coordinates.
std::expected<CapturedImage, std::string>
captureScreenRegion(int x, int y, int width, int height);

// Writes a PNG into the system clipboard (DIB + PNG formats).
std::expected<void, std::string> setClipboardImage(const CapturedImage &image);
std::expected<void, std::string> setClipboardText(std::string_view utf8);

// Saves the image as a PNG under the user's Pictures folder.
std::expected<std::filesystem::path, std::string>
saveScreenshotPng(const CapturedImage &image);

// Shows a native Save As dialog defaulting to the screenshot folder, then
// writes the image as WebP or PNG. Returns std::nullopt when the user cancels.
std::expected<std::optional<std::filesystem::path>, std::string>
saveScreenshotWithDialog(const CapturedImage &image, ScreenshotFormat format,
                         std::string_view dialogTitle);

CapturedImage cropImage(const CapturedImage &source, int x, int y, int width,
                        int height);
std::expected<std::vector<std::uint8_t>, std::string>
encodePng(const CapturedImage &image);
std::string base64Encode(const std::uint8_t *data, std::size_t size);

struct ScreenshotRequest
{
    CapturedImage desktop;
    bool chinese = true;
    ScreenshotFormat saveFormat = ScreenshotFormat::WebP;
    // Runs on a worker thread; recognizes text from the selected area PNG.
    std::function<ScreenshotOcrResult(const std::vector<std::uint8_t> &)>
        recognizePng;
    // Called after the user asks AI about the selected screenshot.
    std::function<void(std::string base64Png)> askAi;
    // Starts recording the selected area; coordinates are absolute virtual
    // screen physical pixels.
    std::function<void(int x, int y, int width, int height,
                       RecordingFormat format)>
        startRecording;
    // Shows a short toast after an action finishes (copy / save / errors).
    std::function<void(std::string detail, bool error)> notify;
    // Called once the overlay is hidden, either after an action or cancel.
    std::function<void()> onFinished;
};

class ScreenshotOverlay
{
public:
    virtual ~ScreenshotOverlay() = default;
    // Shows the frozen desktop and lets the user select and edit an area.
    virtual void show(ScreenshotRequest request) = 0;
    virtual void cancel() = 0;
};
} // namespace zenny::core
