#include "screen_recorder.h"
#include "screenshot.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <spdlog/spdlog.h>
#include <utility>

namespace zenny::core
{
ScreenRecorder::~ScreenRecorder()
{
    stop();
    join();
}

std::expected<void, std::string>
ScreenRecorder::start(ScreenRecordingSpec spec,
                      ScreenRecordingFinished onFinished)
{
    if (m_thread.joinable()) {
        return std::unexpected("screen recorder is already running");
    }
    if (spec.outputPath.empty() || spec.width <= 0 || spec.height <= 0 ||
        spec.fps <= 0 || spec.fps > 60)
    {
        return std::unexpected("invalid recording configuration");
    }
    m_spec = std::move(spec);
    m_onFinished = std::move(onFinished);
    m_stop = false;
    m_finished = false;
    m_thread = std::thread([this] { run(); });
    return {};
}

void ScreenRecorder::stop()
{
    m_stop.store(true);
}

bool ScreenRecorder::recording() const
{
    return !m_finished.load();
}

bool ScreenRecorder::finished() const
{
    return m_finished.load();
}

void ScreenRecorder::join()
{
    if (m_thread.joinable()) {
        m_thread.join();
    }
}

void ScreenRecorder::run()
{
    std::string error;
    std::unique_ptr<VideoEncoder> encoder =
        m_spec.format == RecordingFormat::Gif ? createGifEncoder()
                                              : createMp4Encoder();
    RecordingConfig config;
    config.format = m_spec.format;
    config.outputPath = m_spec.outputPath;
    config.width = m_spec.width;
    config.height = m_spec.height;
    config.fps = m_spec.fps;
    if (!encoder) {
        error = "video encoder is not available on this platform";
    }
    else if (auto started = encoder->start(config); !started) {
        error = started.error();
    }
    else {
        const auto startTime = std::chrono::steady_clock::now();
        const double frameMs = 1000.0 / static_cast<double>(m_spec.fps);
        std::int64_t frameIndex = 0;
        while (!m_stop.load()) {
            auto frame = captureScreenRegion(m_spec.x, m_spec.y, m_spec.width,
                                             m_spec.height);
            if (!frame) {
                error = frame.error();
                encoder->cancel();
                break;
            }
            RecordedFrame recorded;
            recorded.pixels = frame->pixels.data();
            recorded.width = frame->width;
            recorded.height = frame->height;
            recorded.stride = frame->stride;
            recorded.timestampMs =
                static_cast<std::int64_t>(std::llround(frameIndex * frameMs));
            if (auto written = encoder->writeFrame(recorded); !written) {
                error = written.error();
                encoder->cancel();
                break;
            }
            ++frameIndex;
            const auto deadline =
                startTime + std::chrono::microseconds(static_cast<std::int64_t>(
                                std::llround(frameIndex * frameMs * 1000.0)));
            std::this_thread::sleep_until(deadline);
        }
        if (error.empty()) {
            if (auto finished = encoder->finish(); !finished) {
                error = finished.error();
            }
        }
    }
    m_finished = true;
    if (!error.empty()) {
        spdlog::error("[recording] {}", error);
    }
    if (m_onFinished) {
        if (error.empty()) {
            m_onFinished(m_spec.outputPath);
        }
        else {
            m_onFinished(std::unexpected(error));
        }
    }
}
} // namespace zenny::core
