#include "core/audio_decode.h"
#include "core/wav_decoder.h"
#include "core/wav_encoder.h"

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <string_view>

TEST_CASE("PCM WAV encoder writes a valid stereo little-endian header", "[wav]")
{
    constexpr std::array<std::uint8_t, 8> pcm{0x01, 0x02, 0xfe, 0xff,
                                              0,    0x80, 0xff, 0x7f};
    const auto wav = zenny::core::encodePcm16Wav(pcm, 48000, 2);
    REQUIRE(wav);
    REQUIRE(wav->size() == 52);
    REQUIRE(std::string_view(reinterpret_cast<const char *>(wav->data()), 4) ==
            "RIFF");
    REQUIRE(wav->at(4) == 44);
    REQUIRE(wav->at(22) == 2);
    REQUIRE(wav->at(24) == 0x80);
    REQUIRE(wav->at(25) == 0xbb);
    REQUIRE(wav->at(28) == 0x00);
    REQUIRE(wav->at(29) == 0xee);
    REQUIRE(wav->at(30) == 0x02);
    REQUIRE(wav->at(32) == 4);
    REQUIRE(std::equal(pcm.begin(), pcm.end(), wav->begin() + 44));
    const auto decoded = zenny::core::decodePcm16Wav(*wav);
    REQUIRE(decoded);
    REQUIRE(decoded->sampleRate == 48000);
    REQUIRE(decoded->channels == 2);
    const auto native = zenny::core::decodeNativeAudio(*wav, {100});
    REQUIRE(native);
    REQUIRE(native->sampleRate == 48000);
    REQUIRE(native->channels == 2);
    REQUIRE(native->samples.size() == 4);
    REQUIRE(native->samples[0] == 513);
    REQUIRE(native->samples[1] == -2);
    REQUIRE_FALSE(zenny::core::decodeNativeAudio(*wav, {1}));
    REQUIRE(std::equal(pcm.begin(), pcm.end(), decoded->samples.begin()));
    auto truncated = *wav;
    truncated.pop_back();
    REQUIRE_FALSE(zenny::core::decodePcm16Wav(truncated));
    REQUIRE_FALSE(zenny::core::encodePcm16Wav(pcm, 0, 2));
    REQUIRE_FALSE(zenny::core::encodePcm16Wav(pcm, 48000, 3));
    REQUIRE_FALSE(
        zenny::core::encodePcm16Wav(pcm, std::numeric_limits<int>::max(), 2));
}
