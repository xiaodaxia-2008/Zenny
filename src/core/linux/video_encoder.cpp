#include "../video_encoder.h"

#include "../app_data_dir.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace zenny::core
{
namespace
{
std::string shellQuote(const std::string &value)
{
    std::string result = "'";
    for (const char c : value) {
        if (c == '\'') {
            result += "'\\''";
        }
        else {
            result.push_back(c);
        }
    }
    result.push_back('\'');
    return result;
}

class FfmpegCliEncoder final : public VideoEncoder
{
public:
    ~FfmpegCliEncoder() override
    {
        cancel();
    }

    std::expected<void, std::string>
    start(const RecordingConfig &config) override
    {
        if (m_pipe) {
            return std::unexpected("MP4 encoder already started");
        }
        if (config.width <= 0 || config.height <= 0 ||
            (config.width % 2) != 0 || (config.height % 2) != 0 ||
            config.fps <= 0 || config.outputPath.empty())
        {
            return std::unexpected("invalid MP4 recording configuration");
        }
        std::error_code ec;
        const auto parent = config.outputPath.parent_path();
        if (!parent.empty()) {
            std::filesystem::create_directories(parent, ec);
            if (ec) {
                return std::unexpected("cannot create recording directory: " +
                                       ec.message());
            }
        }
        std::string bitrateArgs;
        if (config.bitrateKbps > 0) {
            const int kbps = std::clamp(config.bitrateKbps, 100, 50000);
            bitrateArgs = " -b:v " + std::to_string(kbps) + "k -maxrate " +
                          std::to_string(kbps) + "k -bufsize " +
                          std::to_string(kbps * 2) + "k";
        }
        const std::string codecName =
            config.codec == RecordingCodec::H265 ? "libx265" : "libx264";
        const std::string command =
            "ffmpeg -hide_banner -loglevel error -y -f rawvideo -pix_fmt bgra "
            "-s " +
            std::to_string(config.width) + "x" + std::to_string(config.height) +
            " -r " + std::to_string(config.fps) + " -i pipe:0 -an -c:v " +
            codecName + " -preset ultrafast -pix_fmt yuv420p" + bitrateArgs +
            " " + shellQuote(config.outputPath.string());
        m_pipe = popen(command.c_str(), "w");
        if (!m_pipe) {
            return std::unexpected("cannot start ffmpeg for recording");
        }
        m_config = config;
        m_frameCount = 0;
        return {};
    }

    std::expected<void, std::string>
    writeFrame(const RecordedFrame &frame) override
    {
        if (!m_pipe) {
            return std::unexpected("MP4 encoder is not started");
        }
        if (!frame.pixels || frame.width != m_config.width ||
            frame.height != m_config.height || frame.stride < frame.width * 4)
        {
            return std::unexpected("invalid MP4 frame");
        }
        const std::size_t rowBytes = static_cast<std::size_t>(frame.width) * 4;
        for (int row = 0; row < frame.height; ++row) {
            const auto *source =
                frame.pixels + static_cast<std::size_t>(row) * frame.stride;
            if (std::fwrite(source, 1, rowBytes, m_pipe) != rowBytes) {
                return std::unexpected("cannot write frame to ffmpeg");
            }
        }
        ++m_frameCount;
        return {};
    }

    std::expected<void, std::string> finish() override
    {
        if (!m_pipe) {
            return std::unexpected("MP4 encoder is not started");
        }
        if (m_frameCount == 0) {
            cancel();
            return std::unexpected("MP4 contains no frames");
        }
        std::fflush(m_pipe);
        const int status = pclose(m_pipe);
        m_pipe = nullptr;
        if (status != 0) {
            std::error_code ec;
            std::filesystem::remove(m_config.outputPath, ec);
            m_config.outputPath.clear();
            return std::unexpected("ffmpeg failed to encode MP4");
        }
        m_config.outputPath.clear();
        return {};
    }

    void cancel() override
    {
        if (m_pipe) {
            pclose(m_pipe);
            m_pipe = nullptr;
        }
        if (!m_config.outputPath.empty()) {
            std::error_code ec;
            std::filesystem::remove(m_config.outputPath, ec);
            m_config.outputPath.clear();
        }
    }

private:
    RecordingConfig m_config;
    FILE *m_pipe = nullptr;
    std::uint64_t m_frameCount = 0;
};
} // namespace

std::unique_ptr<VideoEncoder> createMp4Encoder()
{
    return std::make_unique<FfmpegCliEncoder>();
}

std::expected<std::filesystem::path, std::string>
defaultRecordingPath(RecordingFormat format)
{
    const char *home = std::getenv("HOME");
    std::filesystem::path directory =
        (home && *home)
            ? std::filesystem::path(home) / "Videos" / "ZenVoxRecordings"
            : appDataDir() / "recordings";
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec) {
        return std::unexpected("cannot create recording directory: " +
                               ec.message());
    }
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    char name[64]{};
    std::strftime(name, sizeof(name), "zenvox_recording_%Y%m%d_%H%M%S", &local);
    const char *extension = format == RecordingFormat::Gif ? ".gif" : ".mp4";
    std::filesystem::path path = directory / (std::string(name) + extension);
    int suffix = 1;
    while (std::filesystem::exists(path, ec)) {
        path = directory /
               (std::string(name) + "_" + std::to_string(suffix++) + extension);
    }
    return path;
}
} // namespace zenny::core
