#pragma once
#include "application_api.h"
#include "http_client.h"
#include <deque>
#include <expected>
#include <functional>
#include <mutex>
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

// One completed correction round: the text as it was, and what the model
// returned. Later rounds replay these as conversation context.
struct PolishTurn
{
    std::string input;
    std::string output;
};

// Keeps the most recent correction rounds for reuse as conversation history.
// Shared by the voice polish and the selection revision flows, so it is
// thread-safe and bounded by maxRounds.
class PolishHistory
{
public:
    explicit PolishHistory(std::size_t maxRounds = 20);

    void setMaxRounds(std::size_t maxRounds);
    std::size_t maxRounds() const;
    std::vector<PolishTurn> turns() const;
    void record(std::string input, std::string output);
    void clear();

private:
    mutable std::mutex m_mutex;
    std::size_t m_maxRounds = 20;
    std::deque<PolishTurn> m_turns;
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
           const std::string &context, const std::string &hotwords,
           const std::vector<PolishTurn> &history = {});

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
