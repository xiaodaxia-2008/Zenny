#pragma once

#include <cstdint>
#include <expected>
#include <span>
#include <string>

namespace zenny::core
{
// The sample view refers to the input buffer, which must remain alive.
struct Pcm16WavView
{
    int sampleRate;
    int channels;
    std::span<const std::uint8_t> samples;
};

std::expected<Pcm16WavView, std::string>
decodePcm16Wav(std::span<const std::uint8_t> input);
} // namespace zenny::core
