#pragma once
#include "asr_service.h"
#include "http_client.h"

#include <chrono>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace zenny::core
{
// Connection settings for an online ASR provider stored in asrPresets.
struct OnlineAsrConfig
{
    std::string type = "Gemini";
    std::string endpoint;
    std::string model;
    std::string apiKey;
    std::string apiRevision;
};

// Builds the Gemini Interactions request body carrying one base64 MP3 clip.
std::string buildGeminiAsrRequest(const OnlineAsrConfig &config,
                                  std::string_view base64Audio);

// Extracts the transcript from a Gemini Interactions response body. Throws
// std::runtime_error on API errors or malformed responses.
std::string parseGeminiAsrResponse(std::string_view body);

// Unified speech recognizer: either a local sherpa-onnx model or an online
// provider. It mirrors AsrService so the runtime can switch between both
// without caring which one is selected. Online providers do not support
// streaming.
class SpeechRecognizer final
{
public:
    explicit SpeechRecognizer(const AsrConfig &config);
    SpeechRecognizer(OnlineAsrConfig config, HttpClient &http);
    ~SpeechRecognizer();

    SpeechRecognizer(const SpeechRecognizer &) = delete;
    SpeechRecognizer &operator=(const SpeechRecognizer &) = delete;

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
    std::string transcribeOnline(std::span<const std::uint8_t> pcm, int rate,
                                 int channels);
    AsrService &requireLocal(std::string_view operation);

    std::unique_ptr<AsrService> m_local;
    std::optional<OnlineAsrConfig> m_online;
    HttpClient *m_http = nullptr;
};
} // namespace zenny::core
