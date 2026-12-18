#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <string>

namespace zenny::core
{
enum class RecordingFormat
{
    Gif,
    Mp4,
};

enum class RecordingCodec
{
    H264,
    H265,
};

struct RecordingConfig
{
    RecordingFormat format = RecordingFormat::Gif;
    RecordingCodec codec = RecordingCodec::H264;
    std::filesystem::path outputPath;
    int width = 0;
    int height = 0;
    int fps = 15;
    // Target average video bitrate in kilobits per second; 0 = automatic.
    int bitrateKbps = 0;
    bool audioEnabled = false;
    int audioSampleRate = 48000;
    int audioChannels = 2;
};

struct RecordedAudio
{
    const std::int16_t *samples = nullptr;
    int frames = 0;
    int channels = 2;
    int sampleRate = 48000;
    std::int64_t timestampMs = 0;
};

struct RecordedFrame
{
    // Top-left origin, BGRA8, tightly packed or with a larger stride.
    const std::uint8_t *pixels = nullptr;
    int width = 0;
    int height = 0;
    int stride = 0;
    std::int64_t timestampMs = 0;
};

class VideoEncoder
{
public:
    virtual ~VideoEncoder() = default;
    virtual std::expected<void, std::string>
    start(const RecordingConfig &config) = 0;
    virtual std::expected<void, std::string>
    writeFrame(const RecordedFrame &frame) = 0;

    virtual std::expected<void, std::string>
    writeAudio(const RecordedAudio &audio)
    {
        (void)audio;
        return {};
    }

    virtual std::expected<void, std::string> finish() = 0;
    virtual void cancel() = 0;
};

std::unique_ptr<VideoEncoder> createGifEncoder();
std::unique_ptr<VideoEncoder> createMp4Encoder();

std::expected<std::filesystem::path, std::string>
defaultRecordingPath(RecordingFormat format);
} // namespace zenny::core
