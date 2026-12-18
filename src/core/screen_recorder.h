#pragma once

#include "recording_options.h"
#include "video_encoder.h"

#include <atomic>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>

namespace zenny::core
{
struct ScreenRecordingSpec
{
    RecordingFormat format = RecordingFormat::Gif;
    std::filesystem::path outputPath;
    // Absolute virtual-screen physical coordinates.
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    int fps = 15;
    // Cap the longer output edge (0 = keep the source resolution).
    int maxLongEdge = 0;
    // Target video bitrate in kbps; 0 = automatic.
    int bitrateKbps = 0;
    RecordingCodec codec = RecordingCodec::H264;
    RecordingAudioSource audioSource = RecordingAudioSource::None;
    bool mouseHighlight = false;
    bool keyboardDisplay = false;
};

using ScreenRecordingFinished =
    std::function<void(std::expected<std::filesystem::path, std::string>)>;

class ScreenRecorder final
{
public:
    ScreenRecorder() = default;
    ~ScreenRecorder();
    ScreenRecorder(const ScreenRecorder &) = delete;
    ScreenRecorder &operator=(const ScreenRecorder &) = delete;

    std::expected<void, std::string> start(ScreenRecordingSpec spec,
                                           ScreenRecordingFinished onFinished);
    void stop();
    void pause();
    void resume();
    bool recording() const;
    bool paused() const;
    bool finished() const;
    void join();

private:
    void run();

    ScreenRecordingSpec m_spec;
    ScreenRecordingFinished m_onFinished;
    std::atomic_bool m_stop{false};
    std::atomic_bool m_paused{false};
    std::atomic_bool m_finished{true};
    std::thread m_thread;
};
} // namespace zenny::core
