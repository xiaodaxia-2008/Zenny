#include "ffmpeg_decode.h"
#include "audio_process.h"
#include "wav_encoder.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>

namespace zenny::core
{
namespace
{
std::vector<std::int16_t> decodeAudio(std::span<const std::uint8_t> input);
std::vector<unsigned char> decodeWithFfmpeg(std::span<const std::uint8_t> input,
                                            AudioDecoderOutput format,
                                            std::chrono::milliseconds timeout);
} // namespace

std::expected<DecodedAudio, std::string>
decodeAudioFile(std::span<const std::uint8_t> input,
                std::chrono::milliseconds timeout)
{
    if (input.empty() || timeout.count() <= 0) {
        return std::unexpected("audio input or timeout is invalid");
    }
    constexpr std::size_t maxFrames = 192000ULL * 3600 * 4;
    auto native = decodeNativeAudio(input, {maxFrames});
    if (native) {
        return std::move(*native);
    }
    if (native.error() != std::errc::not_supported) {
        return std::unexpected(native.error().message());
    }
    try {
        const auto wav = decodeWithFfmpeg(
            input, AudioDecoderOutput::SourceFormatWav, timeout);
        auto decoded = decodeNativeAudio(wav, {maxFrames});
        if (!decoded) {
            return std::unexpected(decoded.error().message());
        }
        return std::move(*decoded);
    }
    catch (const std::exception &error) {
        return std::unexpected(error.what());
    }
}

std::expected<std::vector<std::uint8_t>, std::string>
encodeAudio(std::span<const std::uint8_t> pcm, int sampleRate, int channels,
            AudioExportFormat format, std::chrono::milliseconds timeout)
{
    if (timeout.count() <= 0) {
        return std::unexpected("invalid audio encoding timeout");
    }
    const auto wav = encodePcm16Wav(pcm, sampleRate, channels);
    if (!wav) {
        return std::unexpected(wav.error());
    }
    try {
        return decodeWithFfmpeg(*wav,
                                format == AudioExportFormat::Mp3
                                    ? AudioDecoderOutput::Mp3
                                    : AudioDecoderOutput::M4a,
                                timeout);
    }
    catch (const std::exception &error) {
        return std::unexpected(error.what());
    }
}

std::expected<DecodedAudio, std::string>
decodeRecognitionAudio(std::span<const std::uint8_t> input, int sampleRate)
{
    if (sampleRate != 0 && sampleRate != 16000) {
        return std::unexpected("unsupported recognition sample rate");
    }
    const auto decoded = decodeNativeAudio(input, {192000ULL * 600, sampleRate,
                                                   sampleRate ? 1 : 0,
                                                   std::chrono::minutes(10)});
    if (decoded) {
        DecodedAudio result;
        result.sampleRate = decoded->sampleRate;
        result.channels = 1;
        const auto frames = decoded->samples.size() / decoded->channels;
        result.samples.reserve(frames);
        for (std::size_t frame = 0; frame < frames; ++frame) {
            std::int64_t sum = 0;
            for (int channel = 0; channel < decoded->channels; ++channel) {
                sum += decoded->samples[frame * decoded->channels + channel];
            }
            result.samples.push_back(
                static_cast<std::int16_t>(sum / decoded->channels));
        }
        return result;
    }
    if (decoded.error() != std::errc::not_supported) {
        if (decoded.error() == std::errc::value_too_large) {
            return std::unexpected("decoded audio exceeds 10 minutes");
        }
        return std::unexpected(decoded.error().message());
    }
    try {
        return DecodedAudio{decodeAudio(input), 16000, 1};
    }
    catch (const std::exception &error) {
        return std::unexpected(error.what());
    }
}

namespace
{
std::vector<std::int16_t> decodeAudio(std::span<const std::uint8_t> input)
{
    if (input.empty() || input.size() > 32 * 1024 * 1024) {
        throw std::invalid_argument("audio body must contain 1..32 MiB");
    }
    const auto bytes = decodeWithFfmpeg(
        input, AudioDecoderOutput::RecognitionPcm, std::chrono::seconds(120));
    if (bytes.size() % 2 || bytes.size() > 16000 * 2 * 600) {
        throw std::runtime_error(
            "decoded audio is malformed or exceeds 10 minutes");
    }
    std::vector<std::int16_t> samples(bytes.size() / 2);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        samples[i] = static_cast<std::int16_t>(
            static_cast<std::uint16_t>(bytes[2 * i]) |
            (static_cast<std::uint16_t>(bytes[2 * i + 1]) << 8));
    }
    return samples;
}

std::vector<unsigned char> decodeWithFfmpeg(std::span<const std::uint8_t> input,
                                            AudioDecoderOutput format,
                                            std::chrono::milliseconds timeout)
{
    const auto root = std::filesystem::temp_directory_path();
    std::filesystem::path dir;
    std::random_device random;
    for (int i = 0; i < 32; ++i) {
        dir = root / ("zenny-audio-" + std::to_string(random()) + "-" +
                      std::to_string(random()));
        std::error_code ec;
        if (std::filesystem::create_directory(dir, ec)) {
            break;
        }
        dir.clear();
    }
    if (dir.empty()) {
        throw std::runtime_error("cannot create temporary audio directory");
    }

    struct Cleanup
    {
        std::filesystem::path path;

        ~Cleanup()
        {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } cleanup{dir};

    const auto source = dir / "input";
    const auto decoded = dir / "audio.pcm";
    {
        std::ofstream file(source, std::ios::binary);
        file.write(reinterpret_cast<const char *>(input.data()),
                   static_cast<std::streamsize>(input.size()));
        if (!file) {
            throw std::runtime_error("cannot write temporary audio");
        }
    }
    runAudioDecoder(source, decoded, format, timeout);
    const auto size = std::filesystem::file_size(decoded);
    constexpr std::uintmax_t maxWavBytes = 2147483648ULL;
    constexpr std::uintmax_t maxRecognitionBytes = 16000 * 2 * 600;
    if (size == 0 ||
        (format == AudioDecoderOutput::RecognitionPcm &&
         size > maxRecognitionBytes) ||
        (format != AudioDecoderOutput::RecognitionPcm && size >= maxWavBytes))
    {
        throw std::runtime_error(
            "decoded audio is empty or exceeds the size limit");
    }
    std::ifstream file(decoded, std::ios::binary);
    std::vector<unsigned char> bytes(static_cast<std::size_t>(size));
    file.read(reinterpret_cast<char *>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    if (!file) {
        throw std::runtime_error("cannot read decoded audio");
    }
    return bytes;
}
} // namespace
} // namespace zenny::core
