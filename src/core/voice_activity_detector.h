#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace zenny::core
{
struct VadConfig
{
    int sampleRate = 16000;
    float energyThreshold = 0.015f;
    float sileroThreshold = 0.5f;
    int preRollMs = 250;
    int minSpeechMs = 200;
    int endSilenceMs = 900;
    int maxUtteranceMs = 30000;
    std::optional<std::filesystem::path> sileroModelPath;
};

// Detects speech utterances from 16 kHz mono PCM16 audio. Uses Silero VAD via
// sherpa-onnx when the model file is available, and falls back to an adaptive
// RMS energy detector otherwise.
class VoiceActivityDetector final
{
public:
    explicit VoiceActivityDetector(VadConfig config = {});
    ~VoiceActivityDetector();

    VoiceActivityDetector(const VoiceActivityDetector &) = delete;
    VoiceActivityDetector &operator=(const VoiceActivityDetector &) = delete;

    // Feeds mono PCM16 samples and returns any completed speech utterances.
    std::vector<std::vector<std::int16_t>>
    acceptSamples(std::span<const std::int16_t> samples);

    // Clears buffered audio and speech state (call after TTS playback ends).
    void reset();

    bool isSpeaking() const;
    bool usingSilero() const;
    float lastLevel() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace zenny::core
