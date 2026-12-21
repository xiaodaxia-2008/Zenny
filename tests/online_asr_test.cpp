#include "core/speech_recognizer.h"

#include <cstdint>
#include <map>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
class FakeHttp final : public zenny::core::HttpClient
{
public:
    zenny::core::HttpResponse
    post(const zenny::core::HttpRequest &request) override
    {
        url = request.url;
        headers = request.headers;
        body = request.body;
        return {
            200,
            R"json({"steps":[{"content":[{"type":"text","text":"你好世界"}]}]})json",
            ""};
    }

    zenny::core::HttpResponse get(const zenny::core::HttpRequest &) override
    {
        return {};
    }

    std::string url;
    std::map<std::string, std::string> headers;
    std::string body;
};
} // namespace

int main()
{
    zenny::core::OnlineAsrConfig config;
    config.endpoint = "https://example.test/v1beta/interactions";
    config.model = "gemini-2.5-flash";
    config.apiKey = "test-key";
    config.apiRevision = "2026-05-20";

    const auto request = nlohmann::json::parse(
        zenny::core::buildGeminiAsrRequest(config, "QUJD"));
    if (request.at("model") != "gemini-2.5-flash") {
        return 1;
    }
    const auto &input = request.at("input");
    if (!input.is_array() || input.size() != 2 ||
        input.at(0).at("type") != "text" ||
        input.at(0).at("text").get<std::string>().empty() ||
        input.at(1).at("type") != "audio" || input.at(1).at("data") != "QUJD" ||
        input.at(1).at("mime_type") != "audio/mp3")
    {
        return 1;
    }

    const auto steps = zenny::core::parseGeminiAsrResponse(
        R"json({"steps":[{"type":"model_output","content":[{"type":"text","text":" hello "},{"type":"text","text":"world "}]}]})json");
    if (steps != "hello world") {
        return 1;
    }
    const auto outputText = zenny::core::parseGeminiAsrResponse(
        R"json({"output_text":" direct answer "})json");
    if (outputText != "direct answer") {
        return 1;
    }

    bool reported = false;
    try {
        (void)zenny::core::parseGeminiAsrResponse(
            R"json({"error":{"code":400,"message":"API key not valid"}})json");
    }
    catch (const std::runtime_error &error) {
        reported = std::string(error.what()).find("API key not valid") !=
                   std::string::npos;
    }
    if (!reported) {
        return 1;
    }

    FakeHttp http;
    zenny::core::SpeechRecognizer recognizer(config, http);
    const std::vector<std::int16_t> samples(16000, 0);
    if (recognizer.transcribePcm(samples, 16000) != "你好世界") {
        return 1;
    }
    if (http.url != config.endpoint ||
        http.headers.at("x-goog-api-key") != "test-key" ||
        http.headers.at("Api-Revision") != "2026-05-20")
    {
        return 1;
    }
    const auto sent = nlohmann::json::parse(http.body);
    if (sent.at("input").at(1).at("mime_type") != "audio/mp3" ||
        sent.at("input").at(1).at("data").get<std::string>().empty())
    {
        return 1;
    }
    if (recognizer.supportsStreaming() || recognizer.streaming()) {
        return 1;
    }
    bool rejected = false;
    try {
        recognizer.startStream();
    }
    catch (const std::runtime_error &) {
        rejected = true;
    }
    if (!rejected) {
        return 1;
    }
    return 0;
}
