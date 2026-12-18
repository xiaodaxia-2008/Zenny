#pragma once

#include "screenshot.h"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zenny::core
{
struct VideoInfo
{
    int width = 0;
    int height = 0;
    double durationMs = 0.0;
    double fps = 0.0;
    bool hasAudio = false;
    // Source video bitrate in bits/s when known (used to cap export quality).
    std::int64_t videoBitRate = 0;
};

struct SubtitleCue
{
    double startMs = 0.0;
    double endMs = 0.0;
    std::string text;
};

struct VideoFrame
{
    CapturedImage image;
    double timestampMs = 0.0;
};

struct VideoSegment
{
    double startMs = 0.0;
    double endMs = 0.0;
    // True when the segment is marked for deletion: it stays on the timeline
    // as a gap but is skipped when exporting the edited video.
    bool deleted = false;
};

enum class VideoExportQuality
{
    Compact,
    Standard,
    High,
};

struct VideoEditOptions
{
    VideoExportQuality quality = VideoExportQuality::Standard;
    double trimStartMs = 0.0;
    // 0 or less means the end of the video.
    double trimEndMs = 0.0;
    // When non-empty, exported clips are concatenated in order and the trim
    // range fields are ignored.
    std::vector<VideoSegment> segments;
    bool burnSubtitles = false;
    std::vector<SubtitleCue> subtitles;
    std::function<void(double)> onProgress;
};

struct AudioPcm
{
    std::vector<std::int16_t> samples;
    int sampleRate = 16000;
    int channels = 1;
};

enum class PreviewPixelFormat
{
    Rgba,
    Nv12,
    Yuv420p,
};

enum class PreviewColorSpace
{
    Bt601,
    Bt709,
    Bt2020,
};

struct VideoPreviewFrame
{
    // Decoded frame size before display rotation is applied.
    int width = 0;
    int height = 0;
    double timestampMs = 0.0;

    // YUV planes used directly by the Vulkan preview renderer.
    PreviewPixelFormat format = PreviewPixelFormat::Rgba;
    std::vector<std::uint8_t> y;
    std::vector<std::uint8_t> u;
    std::vector<std::uint8_t> v;
    int yStride = 0;
    int uStride = 0;
    int vStride = 0;
    bool fullRange = false;
    PreviewColorSpace colorSpace = PreviewColorSpace::Bt709;
    // Clockwise display rotation in degrees: 0, 90, 180 or 270.
    int rotation = 0;

    // CPU fallback frame, already rotated and fitted to the requested size.
    std::vector<std::uint8_t> rgba;
    int rgbaWidth = 0;
    int rgbaHeight = 0;

    bool hasYuv() const
    {
        return format != PreviewPixelFormat::Rgba && !y.empty();
    }
};

// Video decoding/editing abstraction. Implementations live in
// src/core/<platform>/video_editor.cpp.
class VideoEditor
{
public:
    virtual ~VideoEditor() = default;
    virtual std::expected<VideoInfo, std::string>
    probe(const std::filesystem::path &input) = 0;
    virtual std::expected<VideoFrame, std::string>
    frameAt(const std::filesystem::path &input, double timeMs) = 0;
    virtual std::expected<void, std::string>
    exportTrimmed(const std::filesystem::path &input,
                  const std::filesystem::path &output,
                  const VideoEditOptions &options) = 0;
    virtual std::expected<AudioPcm, std::string>
    extractAudio(const std::filesystem::path &input, int sampleRate,
                 int channels) = 0;
};

// Persistent decoder for timeline scrubbing previews. Create it on the thread
// that will call frameAt; the implementation keeps the media reader, decoder
// session and last decoded frame cached between calls.
class VideoPreview
{
public:
    virtual ~VideoPreview() = default;
    // Returns the RGBA frame covering timeMs, scaled down to fit
    // maxWidth x maxHeight while keeping the aspect ratio.
    virtual std::expected<VideoPreviewFrame, std::string>
    frameAt(double timeMs) = 0;
    // Decoded YUV frame (NV12/YUV420P) for the GPU preview renderer.
    virtual std::expected<VideoPreviewFrame, std::string>
    yuvAt(double timeMs) = 0;

    // Output size for the CPU RGBA fallback path.
    virtual void setOutputSize(int, int)
    {
    }
};

std::unique_ptr<VideoEditor> createVideoEditor();

std::expected<std::unique_ptr<VideoPreview>, std::string>
createVideoPreview(const std::filesystem::path &input, int maxWidth,
                   int maxHeight);
} // namespace zenny::core
