#include "wav_encoder.h"

#include <limits>

namespace zenny::core
{
std::expected<std::vector<std::uint8_t>, std::string>
encodePcm16Wav(std::span<const std::uint8_t> pcm, int sampleRate, int channels)
{
    constexpr auto max32 = std::numeric_limits<std::uint32_t>::max();
    if (sampleRate <= 0 || channels <= 0 || channels > 32767) {
        return std::unexpected("Invalid PCM sample rate or channel count");
    }
    const auto blockAlign = static_cast<std::uint32_t>(channels) * 2;
    const auto byteRate = static_cast<std::uint64_t>(sampleRate) * blockAlign;
    if (byteRate > max32 || pcm.empty() || pcm.size() > max32 - 36 ||
        pcm.size() % blockAlign != 0)
    {
        return std::unexpected("Invalid PCM length or byte rate for WAV");
    }
    std::vector<std::uint8_t> wav;
    wav.reserve(44 + pcm.size());
    const auto put16 = [&](std::uint16_t value) {
        wav.push_back(static_cast<std::uint8_t>(value));
        wav.push_back(static_cast<std::uint8_t>(value >> 8));
    };
    const auto put32 = [&](std::uint32_t value) {
        put16(static_cast<std::uint16_t>(value));
        put16(static_cast<std::uint16_t>(value >> 16));
    };
    const auto tag = [&](const char *value) {
        wav.insert(wav.end(), value, value + 4);
    };
    tag("RIFF");
    put32(static_cast<std::uint32_t>(36 + pcm.size()));
    tag("WAVE");
    tag("fmt ");
    put32(16);
    put16(1);
    put16(static_cast<std::uint16_t>(channels));
    put32(static_cast<std::uint32_t>(sampleRate));
    put32(static_cast<std::uint32_t>(byteRate));
    put16(static_cast<std::uint16_t>(blockAlign));
    put16(16);
    tag("data");
    put32(static_cast<std::uint32_t>(pcm.size()));
    wav.insert(wav.end(), pcm.begin(), pcm.end());
    return wav;
}
} // namespace zenny::core
