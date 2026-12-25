#include "voice_chat_client.h"

#include "wav_encoder.h"

#include <cpr/cpr.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstring>

namespace zenny::core
{
std::string stripMarkdownForSpeech(const std::string &markdown)
{
    std::string out;
    out.reserve(markdown.size());
    bool inCodeFence = false;
    std::size_t pos = 0;
    while (pos < markdown.size()) {
        std::size_t end = markdown.find('\n', pos);
        if (end == std::string::npos) {
            end = markdown.size();
        }
        std::string line = markdown.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const auto firstNonSpace = line.find_first_not_of(" \t");
        const std::string trimmed = firstNonSpace == std::string::npos
                                        ? std::string{}
                                        : line.substr(firstNonSpace);
        if (trimmed.starts_with("```")) {
            if (!inCodeFence) {
                inCodeFence = true;
                if (!out.empty() && out.back() != ' ') {
                    out.push_back(' ');
                }
                out += "代码片段已省略。";
            }
            else {
                inCodeFence = false;
            }
        }
        else if (!inCodeFence && !trimmed.empty()) {
            // Strip heading hashes, blockquotes, and list markers.
            std::size_t start = 0;
            while (start < trimmed.size() &&
                   (trimmed[start] == '#' || trimmed[start] == '>' ||
                    trimmed[start] == ' '))
            {
                ++start;
            }
            if (start == 0 &&
                (trimmed.starts_with("- ") || trimmed.starts_with("* ") ||
                 trimmed.starts_with("+ ")))
            {
                start = 2;
            }
            std::string cleaned;
            for (std::size_t i = start; i < trimmed.size(); ++i) {
                const char ch = trimmed[i];
                // Convert Markdown links [label](url) -> label.
                if (ch == '[') {
                    const auto closeBracket = trimmed.find(']', i + 1);
                    if (closeBracket != std::string::npos &&
                        closeBracket + 1 < trimmed.size() &&
                        trimmed[closeBracket + 1] == '(')
                    {
                        const auto closeParen =
                            trimmed.find(')', closeBracket + 2);
                        if (closeParen != std::string::npos) {
                            cleaned +=
                                trimmed.substr(i + 1, closeBracket - i - 1);
                            i = closeParen;
                            continue;
                        }
                    }
                }
                if (ch == '`' || ch == '*' || ch == '_') {
                    continue;
                }
                cleaned.push_back(ch);
            }
            if (!cleaned.empty()) {
                if (!out.empty() && out.back() != ' ') {
                    out.push_back(' ');
                }
                out += cleaned;
            }
        }
        if (end == markdown.size()) {
            break;
        }
        pos = end + 1;
    }
    const auto first = out.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = out.find_last_not_of(" \t\r\n");
    return out.substr(first, last - first + 1);
}

std::expected<std::string, std::string>
transcribeUtteranceLocal(std::span<const std::int16_t> pcm16, int sampleRate,
                         const std::string &baseUrl)
{
    if (pcm16.empty() || sampleRate <= 0) {
        return std::string{};
    }
    const std::span<const std::uint8_t> bytes(
        reinterpret_cast<const std::uint8_t *>(pcm16.data()),
        pcm16.size() * sizeof(std::int16_t));
    auto wav = encodePcm16Wav(bytes, sampleRate, 1);
    if (!wav) {
        return std::unexpected(wav.error());
    }
    const std::string wavBody(reinterpret_cast<const char *>(wav->data()),
                              wav->size());
    const auto response = cpr::Post(
        cpr::Url{baseUrl + "/v1/audio/transcriptions"},
        cpr::Multipart{
            {"file",
             cpr::Buffer{wavBody.begin(), wavBody.end(), "utterance.wav"},
             "audio/wav"},
            {"response_format", "json"},
        },
        cpr::Timeout{std::chrono::seconds(30)});
    if (response.error) {
        return std::unexpected("ASR request failed: " + response.error.message);
    }
    if (response.status_code < 200 || response.status_code >= 300) {
        return std::unexpected("ASR HTTP " +
                               std::to_string(response.status_code) + ": " +
                               response.text);
    }
    try {
        const auto doc = nlohmann::json::parse(response.text);
        return doc.value("text", std::string{});
    }
    catch (const std::exception &ex) {
        return std::unexpected(std::string("Invalid ASR JSON: ") + ex.what());
    }
}

std::expected<std::vector<std::uint8_t>, std::string>
synthesizeSpeechLocal(const std::string &text, const std::string &baseUrl,
                      float speed)
{
    if (text.empty()) {
        return std::vector<std::uint8_t>{};
    }
    const nlohmann::json payload = {
        {"input", text},
        {"response_format", "wav"},
        {"speed", speed},
    };
    const auto response = cpr::Post(
        cpr::Url{baseUrl + "/v1/audio/speech"},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{payload.dump()}, cpr::Timeout{std::chrono::seconds(45)});
    if (response.error) {
        return std::unexpected("TTS request failed: " + response.error.message);
    }
    if (response.status_code < 200 || response.status_code >= 300) {
        return std::unexpected("TTS HTTP " +
                               std::to_string(response.status_code) + ": " +
                               response.text);
    }
    std::vector<std::uint8_t> bytes(response.text.size());
    if (!bytes.empty()) {
        std::memcpy(bytes.data(), response.text.data(), bytes.size());
    }
    return bytes;
}
} // namespace zenny::core
