#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace zenny::core
{
enum class AsrModel
{
    SenseVoice,
    FunAsrNano,
    StreamingParaformer
};

struct AsrModelFiles
{
    std::string tokens;
    std::string encoder;
    std::string decoder;
    std::string senseVoiceModel;
    std::string funAsrEncoderAdaptor;
    std::string funAsrLlm;
    std::string funAsrEmbedding;
    std::string funAsrTokenizer;
    std::string punctuationModel;
};

struct AsrConfig
{
    AsrModel model = AsrModel::SenseVoice;
    std::filesystem::path modelsDir;
    // Overrides the default modelsDir/sherpa-onnx-silero-vad lookup.
    std::optional<std::filesystem::path> vadModelPath;
    std::string modelDirName;
    AsrModelFiles files;
    int sampleRate = 16000;
    int featureDim = 80;
    int numThreads = 2;
    std::string language = "auto";
    std::string modelingUnit = "cjkchar";
    bool senseVoiceUseItn = true;
    std::string funAsrSystemPrompt;
    std::string funAsrUserPrompt;
    int funAsrMaxNewTokens = 128;
    float funAsrTemperature = 1e-6F;
    float funAsrTopP = 0.8F;
    int funAsrSeed = 42;
    bool funAsrItn = true;
    std::vector<std::string> hotwords;
};

class AsrService final
{
public:
    explicit AsrService(const AsrConfig &config);
    ~AsrService();

    std::string transcribePcm(std::span<const std::int16_t> samples, int rate,
                              bool addPunctuation = true);
    std::string transcribeAudio(std::span<const std::uint8_t> data);
    void startStream(std::optional<std::chrono::seconds> maxDuration =
                         std::chrono::minutes(10));
    std::string acceptStream(std::span<const std::uint8_t> pcm);
    std::string acceptStream(std::span<const std::int16_t> samples,
                             int sampleRate, int channels);
    std::string finishStream(bool addPunctuation = true);
    void cancelStream();
    bool streaming() const;
    bool supportsStreaming() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace zenny::core
