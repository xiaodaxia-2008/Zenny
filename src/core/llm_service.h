#pragma once
#include "application_api.h"
#include "http_client.h"
#include <expected>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

namespace zenny::core
{
class ConfigStore;

struct LlmConfig
{
    std::string endpoint;
    std::string model;
    std::string apiKey;
    std::string systemPrompt;
    std::string userPrompt;
    bool managedLocalService = false;
};

struct LlmUsage
{
    double cacheHitTokens = 0;
    double cacheMissTokens = 0;
    double completionTokens = 0;
    double totalTokens = 0;
};

struct LlmOutput
{
    std::string text;
    std::optional<LlmUsage> usage;
};

struct LlmTokenStats
{
    std::uint64_t requests = 0;
    std::uint64_t promptTokens = 0;
    std::uint64_t completionTokens = 0;
    std::uint64_t totalTokens = 0;
    std::uint64_t cacheHitTokens = 0;
};

LlmTokenStats llmTokenStats();
void resetLlmTokenStats();

struct ChatMessage
{
    std::string role;
    std::string content;
    // Optional PNG images attached to this message, base64 encoded.
    std::vector<std::string> imagesBase64;
};

struct ChatResult
{
    std::string text;
    bool configUpdated = false;
};

struct ChatProgressEvent
{
    enum class Kind
    {
        ToolCall,
        ToolResult,
    };

    Kind kind = Kind::ToolCall;
    std::string toolName;
    std::string detail;
    bool ok = true;
};

using ChatProgressCallback = std::function<void(const ChatProgressEvent &)>;

std::expected<ChatResult, std::string>
chat(HttpClient &http, const LlmConfig &config,
     const std::vector<ChatMessage> &messages,
     const ApplicationApi *api = nullptr, ChatProgressCallback onProgress = {});

std::expected<LlmOutput, std::string>
polishText(HttpClient &http, const LlmConfig &config, const std::string &text,
           const std::string &context, const std::string &hotwords);

// Reads the active LLM provider from the application configuration.
LlmConfig loadLlmConfig(const ConfigStore &store);
LlmConfig loadLlmConfigFromDocument(const nlohmann::json &document);

// Batch-corrects subtitle cue texts while preserving entry count and order.
// Each returned element corresponds to the same index of `texts`.
std::expected<std::vector<std::string>, std::string>
correctSubtitles(HttpClient &http, const LlmConfig &config,
                 const std::vector<std::string> &texts,
                 const std::function<bool()> &isCancelled = {},
                 const std::function<void(int, int)> &onProgress = {});
} // namespace zenny::core
