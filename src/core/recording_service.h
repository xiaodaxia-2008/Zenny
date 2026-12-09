#pragma once
#include "miniaudio_capture.h"
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace zenny::core
{
struct RecordingOptions
{
    int sampleRate = 16000;
    int channels = 1;
    std::optional<std::size_t> maxSamples = 16000 * 60 * 10;
    bool retainSamples = true;
    AudioCapture::Samples onSamples;
};

class RecordingService final
{
public:
    explicit RecordingService(std::unique_ptr<AudioCapture> capture =
                                  std::make_unique<MiniaudioCapture>());
    ~RecordingService();
    std::expected<void, std::string> start(RecordingOptions options = {});
    std::expected<std::vector<std::int16_t>, std::string> stop();
    bool recording() const;

private:
    mutable std::mutex m_mutex;
    std::mutex m_samplesMutex;
    std::unique_ptr<AudioCapture> m_capture;
    std::vector<std::int16_t> m_samples;
    RecordingOptions m_options;
    bool m_exceededLimit = false;
    bool m_recording = false;
};
} // namespace zenny::core
