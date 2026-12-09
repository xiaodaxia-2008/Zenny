#pragma once
#include "audio_decode.h"
#include <cstdint>
#include <span>
#include <vector>

namespace zenny::core
{
// Decode up to ten minutes of audio as mono PCM16. A zero sample rate
// preserves the source rate when native decoding is available.
std::expected<DecodedAudio, std::string>
decodeRecognitionAudio(std::span<const std::uint8_t> input, int sampleRate = 0);

// Preserve the source sample rate and channels for file transcription.
std::expected<DecodedAudio, std::string>
decodeAudioFile(std::span<const std::uint8_t> input,
                std::chrono::milliseconds timeout = std::chrono::seconds(30));

enum class AudioExportFormat
{
    Mp3,
    M4a
};
std::expected<std::vector<std::uint8_t>, std::string>
encodeAudio(std::span<const std::uint8_t> pcm, int sampleRate, int channels,
            AudioExportFormat format,
            std::chrono::milliseconds timeout = std::chrono::seconds(120));
} // namespace zenny::core
