#pragma once

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace zenny::core
{
// Input contains interleaved signed 16-bit samples in little-endian byte order.
std::expected<std::vector<std::uint8_t>, std::string>
encodePcm16Wav(std::span<const std::uint8_t> pcm, int sampleRate, int channels);
} // namespace zenny::core
