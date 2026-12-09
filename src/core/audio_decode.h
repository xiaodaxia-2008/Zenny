#pragma once
#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <vector>

namespace zenny::core
{
struct DecodedAudio
{
    std::vector<std::int16_t> samples;
    int sampleRate = 0;
    int channels = 0;
};

struct AudioDecodeOptions
{
    std::size_t maxFrames;
    int sampleRate = 0;
    int channels = 0;
    std::optional<std::chrono::seconds> maxDuration;
};

std::vector<std::uint8_t>
pcm16LittleEndian(std::span<const std::int16_t> samples);

std::vector<std::uint8_t> resampleFloatToPcm16(std::span<const float> samples,
                                               int inputRate, int outputRate);

// Zero sample rate or channel count preserves the input format.
std::expected<DecodedAudio, std::error_code>
decodeNativeAudio(std::span<const std::uint8_t> data,
                  AudioDecodeOptions options);
} // namespace zenny::core
