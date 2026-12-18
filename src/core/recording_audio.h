#pragma once

#include "recording_options.h"

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <string>

namespace zenny::core
{
// Captures system audio and/or microphone audio as interleaved 48 kHz stereo
// PCM16 samples.
class RecordingAudioCapture
{
public:
    using Samples = std::function<void(std::span<const std::int16_t>)>;

    virtual ~RecordingAudioCapture() = default;
    virtual std::expected<void, std::string> start(RecordingAudioSource source,
                                                   Samples onSamples) = 0;
    virtual void stop() = 0;
};

std::unique_ptr<RecordingAudioCapture> createRecordingAudioCapture();
} // namespace zenny::core
