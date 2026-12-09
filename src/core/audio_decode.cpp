#include "audio_decode.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <miniaudio.h>

namespace zenny::core
{
std::vector<std::uint8_t> resampleFloatToPcm16(std::span<const float> samples,
                                               int inputRate, int outputRate)
{
    if (samples.empty() || inputRate <= 0 || outputRate <= 0) {
        return {};
    }
    const double ratio = static_cast<double>(outputRate) / inputRate;
    const double count = static_cast<double>(samples.size()) * ratio;
    if (count >
        static_cast<double>(std::numeric_limits<std::size_t>::max() / 2))
    {
        return {};
    }
    const auto outputCount =
        std::max<std::size_t>(1, static_cast<std::size_t>(std::round(count)));
    std::vector<std::int16_t> pcm;
    pcm.reserve(outputCount);
    for (std::size_t i = 0; i < outputCount; ++i) {
        const double position = static_cast<double>(i) / ratio;
        const auto first =
            std::min(static_cast<std::size_t>(position), samples.size() - 1);
        const auto second = std::min(first + 1, samples.size() - 1);
        const double fraction = position - first;
        const auto interpolated = static_cast<float>(
            samples[first] * (1.0 - fraction) + samples[second] * fraction);
        const auto value = std::isfinite(interpolated)
                               ? std::clamp(interpolated, -1.0F, 1.0F)
                               : 0.0F;
        pcm.push_back(static_cast<std::int16_t>(value < 0 ? value * 32768.0F
                                                          : value * 32767.0F));
    }
    return pcm16LittleEndian(pcm);
}

std::vector<std::uint8_t>
pcm16LittleEndian(std::span<const std::int16_t> samples)
{
    std::vector<std::uint8_t> bytes;
    bytes.reserve(samples.size() * 2);
    for (const auto sample : samples) {
        const auto value = static_cast<std::uint16_t>(sample);
        bytes.push_back(static_cast<std::uint8_t>(value));
        bytes.push_back(static_cast<std::uint8_t>(value >> 8));
    }
    return bytes;
}

std::expected<DecodedAudio, std::error_code>
decodeNativeAudio(std::span<const std::uint8_t> data,
                  AudioDecodeOptions options)
{
    auto maxFrames = options.maxFrames;
    if (data.empty() || maxFrames == 0 || options.sampleRate < 0 ||
        (options.sampleRate != 0 &&
         (options.sampleRate < 8000 || options.sampleRate > 192000)) ||
        options.channels < 0 || options.channels > 32 ||
        (options.maxDuration && options.maxDuration->count() <= 0))
    {
        return std::unexpected(
            std::make_error_code(std::errc::invalid_argument));
    }
    ma_decoder decoder{};
    auto config = ma_decoder_config_init(ma_format_s16, options.channels,
                                         options.sampleRate);
    if (ma_decoder_init_memory(data.data(), data.size(), &config, &decoder) !=
        MA_SUCCESS)
    {
        return std::unexpected(std::make_error_code(std::errc::not_supported));
    }

    struct Cleanup
    {
        ma_decoder *decoder;

        ~Cleanup()
        {
            ma_decoder_uninit(decoder);
        }
    } cleanup{&decoder};

    if (options.maxDuration && decoder.outputSampleRate != 0) {
        const auto duration =
            static_cast<std::uint64_t>(options.maxDuration->count());
        if (duration <=
            std::numeric_limits<std::size_t>::max() / decoder.outputSampleRate)
        {
            maxFrames = std::min(
                maxFrames,
                static_cast<std::size_t>(duration * decoder.outputSampleRate));
        }
    }

    if (decoder.outputChannels == 0 || decoder.outputChannels > 32 ||
        decoder.outputSampleRate < 8000 || decoder.outputSampleRate > 192000 ||
        maxFrames >
            std::numeric_limits<std::size_t>::max() / decoder.outputChannels)
    {
        return std::unexpected(std::make_error_code(std::errc::not_supported));
    }
    DecodedAudio output;
    output.sampleRate = static_cast<int>(decoder.outputSampleRate);
    output.channels = static_cast<int>(decoder.outputChannels);
    constexpr std::size_t blockFrames = 4096;
    std::vector<std::int16_t> block(blockFrames * output.channels);
    std::size_t total = 0;
    for (;;) {
        ma_uint64 read = 0;
        const auto status = ma_decoder_read_pcm_frames(&decoder, block.data(),
                                                       blockFrames, &read);
        if (read > maxFrames - total) {
            return std::unexpected(
                std::make_error_code(std::errc::value_too_large));
        }
        output.samples.insert(output.samples.end(), block.begin(),
                              block.begin() + read * output.channels);
        total += static_cast<std::size_t>(read);
        if (status == MA_AT_END || read == 0) {
            if (status != MA_SUCCESS && status != MA_AT_END) {
                return std::unexpected(
                    std::make_error_code(std::errc::io_error));
            }
            break;
        }
        if (status != MA_SUCCESS) {
            return std::unexpected(std::make_error_code(std::errc::io_error));
        }
    }
    if (output.samples.empty()) {
        return std::unexpected(
            std::make_error_code(std::errc::no_message_available));
    }
    return output;
}
} // namespace zenny::core
