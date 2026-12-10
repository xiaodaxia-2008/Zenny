#pragma once
#include "application_api.h"
#include "http_client.h"
#include <expected>
#include <optional>
#include <string>
#include <vector>

namespace zenny::core
{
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

struct ChatMessage
{
    std::string role;
    std::string content;
};

struct ChatResult
{
    std::string text;
    bool configUpdated = false;
};

std::expected<ChatResult, std::string>
chat(HttpClient &http, const LlmConfig &config,
     const std::vector<ChatMessage> &messages,
     const ApplicationApi *api = nullptr);

std::expected<LlmOutput, std::string>
polishText(HttpClient &http, const LlmConfig &config, const std::string &text,
           const std::string &context, const std::string &hotwords);
} // namespace zenny::core
