#pragma once

#include "screenshot.h"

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
};

struct VideoEditOptions
{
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

std::unique_ptr<VideoEditor> createVideoEditor();

// Native "open video" file dialog. Returns std::nullopt when cancelled.
std::expected<std::optional<std::filesystem::path>, std::string>
openVideoFileDialog(std::string_view dialogTitle);
} // namespace zenny::core
