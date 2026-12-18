#include "screen_recorder.h"
#include "frame_overlay.h"
#include "input_tracker.h"
#include "recording_audio.h"
#include "screenshot.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <spdlog/spdlog.h>
#include <utility>
#include <vector>

namespace zenny::core
{
namespace
{
void scaleBgra(const std::uint8_t *src, int srcWidth, int srcHeight,
               int srcStride, std::vector<std::uint8_t> &dst, int dstWidth,
               int dstHeight)
{
    dst.resize(static_cast<std::size_t>(dstWidth) *
               static_cast<std::size_t>(dstHeight) * 4);
    const float scaleX = static_cast<float>(srcWidth) / dstWidth;
    const float scaleY = static_cast<float>(srcHeight) / dstHeight;
    for (int y = 0; y < dstHeight; ++y) {
        const float fy = (static_cast<float>(y) + 0.5f) * scaleY - 0.5f;
        const int rawY0 = static_cast<int>(std::floor(fy));
        const int y0 = std::clamp(rawY0, 0, srcHeight - 1);
        const int y1 = std::min(y0 + 1, srcHeight - 1);
        const float wy = std::clamp(fy - static_cast<float>(rawY0), 0.0f, 1.0f);
        auto *outRow = dst.data() + static_cast<std::size_t>(y) * dstWidth * 4;
        const auto *srcRow0 = src + static_cast<std::size_t>(y0) * srcStride;
        const auto *srcRow1 = src + static_cast<std::size_t>(y1) * srcStride;
        for (int x = 0; x < dstWidth; ++x) {
            const float fx = (static_cast<float>(x) + 0.5f) * scaleX - 0.5f;
            const int rawX0 = static_cast<int>(std::floor(fx));
            const int x0 = std::clamp(rawX0, 0, srcWidth - 1);
            const int x1 = std::min(x0 + 1, srcWidth - 1);
            const float wx =
                std::clamp(fx - static_cast<float>(rawX0), 0.0f, 1.0f);
            const auto *p00 = srcRow0 + static_cast<std::size_t>(x0) * 4;
            const auto *p01 = srcRow0 + static_cast<std::size_t>(x1) * 4;
            const auto *p10 = srcRow1 + static_cast<std::size_t>(x0) * 4;
            const auto *p11 = srcRow1 + static_cast<std::size_t>(x1) * 4;
            auto *out = outRow + static_cast<std::size_t>(x) * 4;
            for (int c = 0; c < 4; ++c) {
                const float top = p00[c] * (1.0f - wx) + p01[c] * wx;
                const float bottom = p10[c] * (1.0f - wx) + p11[c] * wx;
                out[c] = static_cast<std::uint8_t>(
                    std::lround(top * (1.0f - wy) + bottom * wy));
            }
        }
    }
}
} // namespace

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
    m_paused = false;
    m_finished = false;
    m_thread = std::thread([this] { run(); });
    return {};
}

void ScreenRecorder::stop()
{
    m_stop.store(true);
}

void ScreenRecorder::pause()
{
    m_paused.store(true);
}

void ScreenRecorder::resume()
{
    m_paused.store(false);
}

bool ScreenRecorder::recording() const
{
    return !m_finished.load();
}

bool ScreenRecorder::paused() const
{
    return m_paused.load();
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
    int outputWidth = m_spec.width;
    int outputHeight = m_spec.height;
    if (m_spec.maxLongEdge > 0) {
        const int longEdge = std::max(m_spec.width, m_spec.height);
        if (longEdge > m_spec.maxLongEdge && longEdge > 0) {
            const double ratio =
                static_cast<double>(m_spec.maxLongEdge) / longEdge;
            if (m_spec.width >= m_spec.height) {
                outputWidth = m_spec.maxLongEdge;
                outputHeight = static_cast<int>(
                    std::lround(static_cast<double>(m_spec.height) * ratio));
            }
            else {
                outputHeight = m_spec.maxLongEdge;
                outputWidth = static_cast<int>(
                    std::lround(static_cast<double>(m_spec.width) * ratio));
            }
            outputWidth = std::max(2, outputWidth & ~1);
            outputHeight = std::max(2, outputHeight & ~1);
        }
    }
    RecordingConfig config;
    config.format = m_spec.format;
    config.codec = m_spec.codec;
    config.outputPath = m_spec.outputPath;
    config.width = outputWidth;
    config.height = outputHeight;
    config.fps = m_spec.fps;
    config.bitrateKbps = m_spec.bitrateKbps;
    constexpr int kAudioRate = 48000;
    constexpr int kAudioChannels = 2;
    config.audioSampleRate = kAudioRate;
    config.audioChannels = kAudioChannels;

    std::unique_ptr<RecordingAudioCapture> audioCapture;
    std::mutex audioMutex;
    std::vector<std::int16_t> audioPending;
    if (m_spec.format == RecordingFormat::Mp4 &&
        m_spec.audioSource != RecordingAudioSource::None)
    {
        audioCapture = createRecordingAudioCapture();
        if (audioCapture) {
            auto startedAudio = audioCapture->start(
                m_spec.audioSource, [&](std::span<const std::int16_t> samples) {
                    if (m_paused.load() || m_stop.load()) {
                        return;
                    }
                    std::lock_guard lock(audioMutex);
                    audioPending.insert(audioPending.end(), samples.begin(),
                                        samples.end());
                });
            if (!startedAudio) {
                spdlog::warn("[recording] Audio capture unavailable: {}",
                             startedAudio.error());
                audioCapture.reset();
            }
        }
    }
    config.audioEnabled = audioCapture != nullptr;
    if (!encoder) {
        error = "video encoder is not available on this platform";
    }
    else if (auto started = encoder->start(config); !started) {
        error = started.error();
    }
    else {
        const auto wallStart = std::chrono::steady_clock::now();
        std::chrono::steady_clock::duration pausedTotal{};
        std::chrono::steady_clock::time_point pauseBegin{};
        bool wasPaused = false;
        const double frameMs = 1000.0 / static_cast<double>(m_spec.fps);
        std::int64_t frameIndex = 0;
        const bool needsScale =
            outputWidth != m_spec.width || outputHeight != m_spec.height;
        std::vector<std::uint8_t> scaled;

        struct TimedKey
        {
            std::string text;
            double atMs = 0.0;
        };

        std::vector<TimedKey> keyHistory;
        std::unique_ptr<InputTracker> inputTracker;
        if (m_spec.mouseHighlight || m_spec.keyboardDisplay) {
            inputTracker = createInputTracker();
            if (inputTracker) {
                auto startedTracker = inputTracker->start();
                if (!startedTracker) {
                    spdlog::warn("[recording] Input tracker unavailable: {}",
                                 startedTracker.error());
                    inputTracker.reset();
                }
            }
        }
        bool wasLeftDown = false;
        double lastClickMs = -10000.0;
        std::int64_t audioFramesWritten = 0;
        std::vector<std::int16_t> silence;
        const auto writeAudio = [&](const std::int16_t *samples, int frames) {
            if (!config.audioEnabled || frames <= 0) {
                return;
            }
            RecordedAudio audio;
            audio.samples = samples;
            audio.frames = frames;
            audio.channels = kAudioChannels;
            audio.sampleRate = kAudioRate;
            audio.timestampMs = audioFramesWritten * 1000 / kAudioRate;
            if (auto written = encoder->writeAudio(audio); !written) {
                error = written.error();
                return;
            }
            audioFramesWritten += frames;
        };
        const auto pumpAudio = [&](double targetMs, bool finalFlush) {
            if (!config.audioEnabled || !error.empty()) {
                return;
            }
            std::vector<std::int16_t> chunk;
            {
                std::lock_guard lock(audioMutex);
                chunk.swap(audioPending);
            }
            chunk.resize(chunk.size() - chunk.size() % kAudioChannels);
            if (!chunk.empty()) {
                writeAudio(chunk.data(),
                           static_cast<int>(chunk.size() / kAudioChannels));
                if (!error.empty()) {
                    return;
                }
            }
            const std::int64_t targetFrames = static_cast<std::int64_t>(
                std::max(0.0, targetMs) * kAudioRate / 1000.0);
            const std::int64_t margin =
                finalFlush ? 0 : static_cast<std::int64_t>(kAudioRate / 4);
            while (audioFramesWritten + margin < targetFrames) {
                const std::int64_t frames = std::min<std::int64_t>(
                    finalFlush ? kAudioRate / 10 : kAudioRate / 20,
                    targetFrames - audioFramesWritten);
                if (frames <= 0) {
                    break;
                }
                silence.assign(
                    static_cast<std::size_t>(frames) * kAudioChannels, 0);
                writeAudio(silence.data(), static_cast<int>(frames));
                if (!error.empty()) {
                    return;
                }
            }
        };
        while (!m_stop.load()) {
            if (m_paused.load()) {
                if (!wasPaused) {
                    pauseBegin = std::chrono::steady_clock::now();
                    wasPaused = true;
                    std::lock_guard lock(audioMutex);
                    audioPending.clear();
                    keyHistory.clear();
                    wasLeftDown = false;
                    if (inputTracker) {
                        inputTracker->clear();
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            if (wasPaused) {
                pausedTotal += std::chrono::steady_clock::now() - pauseBegin;
                wasPaused = false;
            }
            auto frame = captureScreenRegion(m_spec.x, m_spec.y, m_spec.width,
                                             m_spec.height);
            if (!frame) {
                error = frame.error();
                encoder->cancel();
                break;
            }
            if (needsScale) {
                scaleBgra(frame->pixels.data(), frame->width, frame->height,
                          frame->stride, scaled, outputWidth, outputHeight);
            }
            std::uint8_t *drawPixels =
                needsScale ? scaled.data() : frame->pixels.data();
            const int drawWidth = needsScale ? outputWidth : frame->width;
            const int drawHeight = needsScale ? outputHeight : frame->height;
            const int drawStride = needsScale ? outputWidth * 4 : frame->stride;
            FrameOverlayOptions overlay;
            overlay.mouseHighlight = m_spec.mouseHighlight;
            overlay.keyboardDisplay = m_spec.keyboardDisplay;
            if (inputTracker) {
                const double nowMs = frameIndex * frameMs;
                const InputSnapshot snapshot = inputTracker->poll();
                for (const auto &label : snapshot.keyLabels) {
                    keyHistory.push_back(TimedKey{label, nowMs});
                }
                while (!keyHistory.empty() &&
                       nowMs - keyHistory.front().atMs > 2500.0)
                {
                    keyHistory.erase(keyHistory.begin());
                }
                for (const auto &key : keyHistory) {
                    const double age = nowMs - key.atMs;
                    const float opacity = static_cast<float>(
                        std::clamp(1.0 - (age - 1200.0) / 1300.0, 0.0, 1.0));
                    overlay.keys.push_back(OverlayKeyLabel{key.text, opacity});
                }
                if (snapshot.cursorValid && snapshot.cursorX >= m_spec.x &&
                    snapshot.cursorX < m_spec.x + m_spec.width &&
                    snapshot.cursorY >= m_spec.y &&
                    snapshot.cursorY < m_spec.y + m_spec.height)
                {
                    overlay.cursorValid = true;
                    overlay.cursorX =
                        static_cast<float>(snapshot.cursorX - m_spec.x) *
                        static_cast<float>(drawWidth) /
                        static_cast<float>(m_spec.width);
                    overlay.cursorY =
                        static_cast<float>(snapshot.cursorY - m_spec.y) *
                        static_cast<float>(drawHeight) /
                        static_cast<float>(m_spec.height);
                }
                if (snapshot.leftButtonDown && !wasLeftDown) {
                    lastClickMs = nowMs;
                }
                wasLeftDown = snapshot.leftButtonDown;
                if (nowMs - lastClickMs <= 250.0) {
                    overlay.clickPulse = static_cast<float>(std::clamp(
                        1.0 - (nowMs - lastClickMs) / 250.0, 0.0, 1.0));
                }
            }
            if (overlay.mouseHighlight || overlay.keyboardDisplay) {
                drawFrameOverlay(drawPixels, drawWidth, drawHeight, drawStride,
                                 overlay);
            }
            RecordedFrame recorded;
            recorded.pixels = drawPixels;
            recorded.width = drawWidth;
            recorded.height = drawHeight;
            recorded.stride = drawStride;
            recorded.timestampMs =
                static_cast<std::int64_t>(std::llround(frameIndex * frameMs));
            if (auto written = encoder->writeFrame(recorded); !written) {
                error = written.error();
                encoder->cancel();
                break;
            }
            ++frameIndex;
            pumpAudio(frameIndex * frameMs, false);
            if (!error.empty()) {
                encoder->cancel();
                break;
            }
            const auto deadline =
                wallStart + pausedTotal +
                std::chrono::microseconds(static_cast<std::int64_t>(
                    std::llround(frameIndex * frameMs * 1000.0)));
            while (!m_stop.load() && !m_paused.load()) {
                const auto now = std::chrono::steady_clock::now();
                if (now >= deadline) {
                    break;
                }
                const auto remaining = deadline - now;
                const auto slice =
                    std::min(remaining, std::chrono::steady_clock::duration(
                                            std::chrono::milliseconds(5)));
                std::this_thread::sleep_for(slice);
            }
        }
        if (inputTracker) {
            inputTracker->stop();
            inputTracker.reset();
        }
        if (audioCapture) {
            audioCapture->stop();
            audioCapture.reset();
        }
        if (error.empty()) {
            pumpAudio(frameIndex * frameMs, true);
            if (!error.empty()) {
                encoder->cancel();
            }
            else if (auto finished = encoder->finish(); !finished) {
                error = finished.error();
            }
        }
    }
    if (audioCapture) {
        audioCapture->stop();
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
