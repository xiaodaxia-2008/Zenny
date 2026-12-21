#include "speech_recognizer.h"
#include "audio_decode.h"
#include "ffmpeg_decode.h"
#include "screenshot.h"

#include <cctype>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <utility>

namespace zenny::core
{
namespace
{
constexpr std::string_view kGeminiPrompt =
    "Transcribe the speech in this audio exactly as spoken. Return only the "
    "transcription text with punctuation, no explanations, speaker labels or "
    "timestamps.";

std::string trim(std::string value)
{
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t\r\n");
    value = value.substr(first, last - first + 1);
    return value;
}

std::string truncate(std::string_view text, std::size_t limit)
{
    if (text.size() <= limit) {
        return std::string(text);
    }
    return std::string(text.substr(0, limit)) + "...";
}

std::string apiErrorDetail(std::string_view body)
{
    try {
        const auto document = nlohmann::json::parse(body);
        if (document.contains("error")) {
            const auto &error = document.at("error");
            if (error.is_object()) {
                return error.value("message", error.dump());
            }
            return error.dump();
        }
        return truncate(document.dump(), 512);
    }
    catch (...) {
        return truncate(body, 512);
    }
}
} // namespace

std::string buildGeminiAsrRequest(const OnlineAsrConfig &config,
                                  std::string_view base64Audio)
{
    nlohmann::json input = nlohmann::json::array();
    input.push_back({{"type", "text"}, {"text", kGeminiPrompt}});
    input.push_back(
        {{"type", "audio"}, {"data", base64Audio}, {"mime_type", "audio/mp3"}});
    const nlohmann::json body = {{"model", config.model}, {"input", input}};
    return body.dump();
}

std::string parseGeminiAsrResponse(std::string_view body)
{
    nlohmann::json document;
    try {
        document = nlohmann::json::parse(body);
    }
    catch (...) {
        throw std::runtime_error("online ASR returned an invalid response: " +
                                 truncate(body, 256));
    }
    if (document.contains("error")) {
        throw std::runtime_error("online ASR error: " + apiErrorDetail(body));
    }
    std::string text;
    if (document.contains("output_text") &&
        document.at("output_text").is_string())
    {
        text = document.at("output_text").get<std::string>();
    }
    else if (document.contains("steps") && document.at("steps").is_array()) {
        for (const auto &step : document.at("steps")) {
            if (!step.is_object() || !step.contains("content") ||
                !step.at("content").is_array())
            {
                continue;
            }
            for (const auto &part : step.at("content")) {
                if (part.is_object() &&
                    part.value("type", std::string{}) == "text" &&
                    part.contains("text") && part.at("text").is_string())
                {
                    text += part.at("text").get<std::string>();
                }
            }
        }
    }
    return trim(std::move(text));
}

SpeechRecognizer::SpeechRecognizer(const AsrConfig &config)
    : m_local(std::make_unique<AsrService>(config))
{
}

SpeechRecognizer::SpeechRecognizer(OnlineAsrConfig config, HttpClient &http)
    : m_online(std::move(config)), m_http(&http)
{
}

SpeechRecognizer::~SpeechRecognizer() = default;

AsrService &SpeechRecognizer::requireLocal(std::string_view operation)
{
    if (!m_local) {
        throw std::runtime_error("online ASR does not support " +
                                 std::string(operation));
    }
    return *m_local;
}

std::string
SpeechRecognizer::transcribeOnline(std::span<const std::uint8_t> pcm, int rate,
                                   int channels)
{
    if (!m_online || !m_http) {
        throw std::runtime_error("online ASR is not configured");
    }
    if (m_online->endpoint.empty() || m_online->model.empty()) {
        throw std::runtime_error("online ASR endpoint or model is missing");
    }
    auto encoded = encodeAudio(pcm, rate, channels, AudioExportFormat::Mp3);
    if (!encoded) {
        throw std::runtime_error("cannot encode audio for online ASR: " +
                                 encoded.error());
    }
    const auto audio = base64Encode(encoded->data(), encoded->size());
    HttpRequest request;
    request.url = m_online->endpoint;
    request.headers["Content-Type"] = "application/json";
    if (!m_online->apiKey.empty()) {
        request.headers["x-goog-api-key"] = m_online->apiKey;
    }
    if (!m_online->apiRevision.empty()) {
        request.headers["Api-Revision"] = m_online->apiRevision;
    }
    request.body = buildGeminiAsrRequest(*m_online, audio);
    request.timeout = std::chrono::minutes(2);
    const auto response = m_http->post(request);
    if (!response.error.empty()) {
        throw std::runtime_error("online ASR request failed: " +
                                 response.error);
    }
    if (response.status < 200 || response.status >= 300) {
        throw std::runtime_error("online ASR HTTP " +
                                 std::to_string(response.status) + ": " +
                                 apiErrorDetail(response.body));
    }
    return parseGeminiAsrResponse(response.body);
}

std::string
SpeechRecognizer::transcribePcm(std::span<const std::int16_t> samples, int rate,
                                bool addPunctuation)
{
    if (m_local) {
        return m_local->transcribePcm(samples, rate, addPunctuation);
    }
    const auto pcm = pcm16LittleEndian(samples);
    return transcribeOnline(pcm, rate, 1);
}

std::string
SpeechRecognizer::transcribeAudio(std::span<const std::uint8_t> data)
{
    if (m_local) {
        return m_local->transcribeAudio(data);
    }
    const auto decoded = decodeRecognitionAudio(data);
    if (!decoded) {
        throw std::runtime_error(decoded.error());
    }
    const auto pcm = pcm16LittleEndian(decoded->samples);
    return transcribeOnline(pcm, decoded->sampleRate, decoded->channels);
}

void SpeechRecognizer::startStream(
    std::optional<std::chrono::seconds> maxDuration)
{
    requireLocal("streaming").startStream(maxDuration);
}

std::string SpeechRecognizer::acceptStream(std::span<const std::uint8_t> pcm)
{
    return requireLocal("streaming").acceptStream(pcm);
}

std::string
SpeechRecognizer::acceptStream(std::span<const std::int16_t> samples,
                               int sampleRate, int channels)
{
    return requireLocal("streaming")
        .acceptStream(samples, sampleRate, channels);
}

std::string SpeechRecognizer::finishStream(bool addPunctuation)
{
    return requireLocal("streaming").finishStream(addPunctuation);
}

void SpeechRecognizer::cancelStream()
{
    if (m_local) {
        m_local->cancelStream();
    }
}

bool SpeechRecognizer::streaming() const
{
    return m_local && m_local->streaming();
}

bool SpeechRecognizer::supportsStreaming() const
{
    return m_local && m_local->supportsStreaming();
}
} // namespace zenny::core
