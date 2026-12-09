#include "wav_decoder.h"

#include <cstring>
#include <limits>

namespace zenny::core
{
namespace
{
std::uint16_t read16(const std::uint8_t *p)
{
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

std::uint32_t read32(const std::uint8_t *p)
{
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}
} // namespace

std::expected<Pcm16WavView, std::string>
decodePcm16Wav(std::span<const std::uint8_t> input)
{
    if (input.size() < 12 || std::memcmp(input.data(), "RIFF", 4) != 0 ||
        std::memcmp(input.data() + 8, "WAVE", 4) != 0)
    {
        return std::unexpected("Not a RIFF/WAVE file");
    }
    const auto riffSize = read32(input.data() + 4);
    if (riffSize < 4 || static_cast<std::uint64_t>(riffSize) + 8 > input.size())
    {
        return std::unexpected("Truncated WAV container");
    }
    input = input.first(static_cast<std::size_t>(riffSize) + 8);
    int sampleRate = 0;
    int channels = 0;
    bool formatFound = false;
    std::span<const std::uint8_t> pcm;
    for (std::size_t offset = 12; offset < input.size();) {
        if (input.size() - offset < 8) {
            return std::unexpected("Truncated WAV chunk header");
        }
        const auto *header = input.data() + offset;
        const std::size_t size = read32(header + 4);
        offset += 8;
        if (size > input.size() - offset ||
            (size & 1U) > input.size() - offset - size)
        {
            return std::unexpected("Truncated WAV chunk");
        }
        if (std::memcmp(header, "fmt ", 4) == 0) {
            if (size < 16 || read16(input.data() + offset) != 1 ||
                read16(input.data() + offset + 14) != 16)
            {
                return std::unexpected("WAV must contain 16-bit PCM");
            }
            const auto *fmt = input.data() + offset;
            const auto rate = read32(fmt + 4);
            channels = read16(fmt + 2);
            if (channels <= 0 || rate == 0 ||
                rate > std::numeric_limits<int>::max() ||
                read16(fmt + 12) != channels * 2)
            {
                return std::unexpected("Invalid WAV format");
            }
            sampleRate = static_cast<int>(rate);
            formatFound = true;
        }
        else if (std::memcmp(header, "data", 4) == 0 && pcm.empty()) {
            pcm = input.subspan(offset, size);
        }
        offset += size + (size & 1U);
    }
    if (!formatFound || pcm.empty() || pcm.size() % (channels * 2) != 0) {
        return std::unexpected("Missing or invalid WAV PCM data");
    }
    return Pcm16WavView{sampleRate, channels, pcm};
}
} // namespace zenny::core
