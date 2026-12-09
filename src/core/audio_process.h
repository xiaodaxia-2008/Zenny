#pragma once
#include <chrono>
#include <filesystem>

namespace zenny::core
{
enum class AudioDecoderOutput
{
    RecognitionPcm,
    SourceFormatWav,
    Mp3,
    M4a
};

// Run FFmpeg without a command shell; throw on failure or timeout.
void runAudioDecoder(
    const std::filesystem::path &input, const std::filesystem::path &output,
    AudioDecoderOutput format = AudioDecoderOutput::RecognitionPcm,
    std::chrono::milliseconds timeout = std::chrono::seconds(120));
} // namespace zenny::core
