#pragma once
#include "http_client.h"
#include <expected>
#include <optional>
#include <string>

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

std::expected<LlmOutput, std::string>
polishText(HttpClient &http, const LlmConfig &config, const std::string &text,
           const std::string &context, const std::string &hotwords);
} // namespace zenny::core
