#include "video_encoder.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <utility>

#define MSF_GIF_IMPL
extern "C" {
#include "msf_gif.h"
}

namespace zenny::core
{
namespace
{
class GifVideoEncoder final : public VideoEncoder
{
public:
    std::expected<void, std::string>
    start(const RecordingConfig &config) override
    {
        if (m_started) {
            return std::unexpected("GIF encoder already started");
        }
        if (config.width <= 0 || config.height <= 0 || config.width > 8192 ||
            config.height > 8192 || config.outputPath.empty())
        {
            return std::unexpected("invalid GIF recording configuration");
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
        m_config = config;
        m_state = {};
        if (!msf_gif_begin(&m_state, config.width, config.height)) {
            return std::unexpected("cannot initialize GIF encoder");
        }
        msf_gif_bgra_flag = 1;
        msf_gif_alpha_threshold = 0;
        m_started = true;
        return {};
    }

    std::expected<void, std::string>
    writeFrame(const RecordedFrame &frame) override
    {
        if (!m_started) {
            return std::unexpected("GIF encoder is not started");
        }
        if (!frame.pixels || frame.width != m_config.width ||
            frame.height != m_config.height || frame.stride < frame.width * 4)
        {
            return std::unexpected("invalid GIF frame");
        }
        const int centiseconds = std::max(
            1,
            static_cast<int>(std::lround(100.0 / std::max(1, m_config.fps))));
        // msf_gif_frame takes ownership-free mutable pointer for reading.
        auto *pixels = const_cast<std::uint8_t *>(frame.pixels);
        if (!msf_gif_frame(&m_state, pixels, centiseconds, 12, frame.stride)) {
            return std::unexpected("cannot encode GIF frame");
        }
        return {};
    }

    std::expected<void, std::string> finish() override
    {
        if (!m_started) {
            return std::unexpected("GIF encoder is not started");
        }
        m_started = false;
        MsfGifResult result = msf_gif_end(&m_state);
        m_state = {};
        if (!result.data || result.dataSize == 0) {
            if (result.data) {
                msf_gif_free(result);
            }
            return std::unexpected("GIF contains no frames");
        }
        std::ofstream output(m_config.outputPath,
                             std::ios::binary | std::ios::trunc);
        if (!output) {
            msf_gif_free(result);
            return std::unexpected("cannot open GIF output file");
        }
        output.write(static_cast<const char *>(result.data),
                     static_cast<std::streamsize>(result.dataSize));
        output.close();
        msf_gif_free(result);
        if (!output) {
            return std::unexpected("cannot write GIF output file");
        }
        return {};
    }

    void cancel() override
    {
        if (m_started) {
            m_started = false;
            MsfGifResult result = msf_gif_end(&m_state);
            m_state = {};
            if (result.data) {
                msf_gif_free(result);
            }
        }
        if (!m_config.outputPath.empty()) {
            std::error_code ec;
            std::filesystem::remove(m_config.outputPath, ec);
            m_config.outputPath.clear();
        }
    }

private:
    RecordingConfig m_config;
    MsfGifState m_state{};
    bool m_started = false;
};
} // namespace

std::unique_ptr<VideoEncoder> createGifEncoder()
{
    return std::make_unique<GifVideoEncoder>();
}
} // namespace zenny::core
