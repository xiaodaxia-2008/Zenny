#pragma once
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace zenny::core
{
std::vector<std::vector<std::uint8_t>>
edgeSynthesizeChunks(const std::string &text, const std::string &voice,
                     double speed);
// Returns MP3 bytes; throws on transport, protocol, or server errors.
std::vector<std::uint8_t>
edgeSynthesize(const std::string &text, const std::string &voice, double speed);

std::expected<std::vector<std::uint8_t>, std::string>
decodeEdgeAudio(std::span<const std::vector<std::uint8_t>> chunks);

std::vector<std::uint8_t> edgeSynthesizePcm(const std::string &text,
                                            const std::string &voice,
                                            double speed);
} // namespace zenny::core
