#include "core/audio_decode.h"
#include "core/edge_tts.h"
#include "core/ffmpeg_decode.h"
#include <fstream>
#include <iterator>
#include <vector>

int main(int argc, char **argv)
{
    const std::vector<std::int16_t> samples{0, 1, -1, -32768, 32767};
    const std::vector<std::uint8_t> expected{0,   0, 1,   0,   255,
                                             255, 0, 128, 255, 127};
    if (zenny::core::pcm16LittleEndian(samples) != expected) {
        return 1;
    }
    const std::vector<float> source{-1.0F, 0.0F, 1.0F};
    const std::vector<std::uint8_t> resampled{0,   128, 0,   192, 0,   0,
                                              255, 63,  255, 127, 255, 127};
    if (zenny::core::resampleFloatToPcm16(source, 1, 2) != resampled) {
        return 1;
    }
    if (argc != 3) {
        return 2;
    }
    const std::vector<std::uint8_t> pcm(16000 * 2, 0);
    const auto mp3 = zenny::core::encodeAudio(
        pcm, 16000, 1, zenny::core::AudioExportFormat::Mp3);
    if (!mp3 || !zenny::core::decodeNativeAudio(*mp3, {32000})) {
        return 1;
    }
    const std::vector<std::vector<std::uint8_t>> chunks{*mp3, *mp3};
    const auto speech = zenny::core::decodeEdgeAudio(chunks);
    if (!speech || speech->size() < 2 * 23000 * 2 ||
        speech->size() > 2 * 25000 * 2)
    {
        return 1;
    }
    std::ifstream file(argv[1], std::ios::binary);
    std::vector<std::uint8_t> input((std::istreambuf_iterator<char>(file)), {});
    if (std::string_view(argv[2]) == "fallback") {
        const auto native = zenny::core::decodeNativeAudio(input, {48000 * 2});
        if (native || native.error() != std::errc::not_supported) {
            return 1;
        }
        const auto decoded = zenny::core::decodeRecognitionAudio(input);
        const auto speaker = zenny::core::decodeRecognitionAudio(input, 16000);
        // A zero sample rate keeps the source rate; an explicit rate resamples.
        return decoded && speaker && decoded->sampleRate == 48000 &&
                       speaker->sampleRate == 16000 && decoded->channels == 1 &&
                       speaker->channels == 1 &&
                       decoded->samples.size() >= 48000 &&
                       speaker->samples.size() >= 15900 &&
                       speaker->samples.size() <= 17000
                   ? 0
                   : 1;
    }
    if (std::string_view(argv[2]) == "mp3") {
        const auto recognition = zenny::core::decodeRecognitionAudio(input);
        const auto speaker = zenny::core::decodeRecognitionAudio(input, 16000);
        if (!recognition || recognition->sampleRate != 48000 ||
            recognition->channels != 1 || !speaker ||
            speaker->sampleRate != 16000 || speaker->channels != 1 ||
            speaker->samples.size() < 15900 || speaker->samples.size() > 16100)
        {
            return 1;
        }
        const auto decoded = zenny::core::decodeNativeAudio(input, {48000 * 2});
        const auto mono =
            zenny::core::decodeNativeAudio(input, {16000 * 2, 16000, 1});
        const auto speech =
            zenny::core::decodeNativeAudio(input, {24000 * 2, 24000, 1});
        if (!speech || speech->sampleRate != 24000 || speech->channels != 1 ||
            speech->samples.size() < 23900 || speech->samples.size() > 24100)
        {
            return 1;
        }
        if (!mono || mono->sampleRate != 16000 || mono->channels != 1 ||
            mono->samples.size() < 15900 || mono->samples.size() > 16100)
        {
            return 1;
        }
        return decoded && decoded->sampleRate == 48000 &&
                       decoded->channels == 2 &&
                       decoded->samples.size() >= 48000 * 2
                   ? 0
                   : 1;
    }
    if (std::string_view(argv[2]) == "valid") {
        const auto limited = zenny::core::decodeNativeAudio(
            input, {192000ULL * 600, 0, 0, std::chrono::seconds(1)});
        if (limited || limited.error() != std::errc::value_too_large) {
            return 1;
        }
    }
    const auto decoded = zenny::core::decodeRecognitionAudio(input, 16000);
    if (std::string_view(argv[2]) == "over") {
        return decoded ? 1 : 0;
    }
    return decoded && decoded->samples.size() == 16000 * 600 ? 0 : 1;
}
