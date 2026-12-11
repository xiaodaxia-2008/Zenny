#include "llm_service.h"
#include "app_data_dir.h"
#include "file_replace.h"
#define AGENT_SDK_CORE_ONLY
#include <httplib.h>
#undef ERROR
#include <agent_sdk.hpp>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace zenny::core
{
namespace
{
std::mutex g_llmStatsMutex;
LlmTokenStats g_llmStats;
bool g_llmStatsLoaded = false;

std::filesystem::path tokenStatsPath()
{
    return appDataDir() / "token_stats.json";
}

void ensureLlmStatsLoadedLocked()
{
    if (g_llmStatsLoaded) {
        return;
    }
    g_llmStatsLoaded = true;
    const auto path = tokenStatsPath();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        return;
    }
    try {
        std::ifstream in(path, std::ios::binary);
        if (!in.is_open()) {
            return;
        }
        const auto doc = nlohmann::json::parse(in);
        g_llmStats.requests = doc.value("requests", std::uint64_t{0});
        g_llmStats.promptTokens = doc.value("promptTokens", std::uint64_t{0});
        g_llmStats.completionTokens =
            doc.value("completionTokens", std::uint64_t{0});
        g_llmStats.totalTokens = doc.value("totalTokens", std::uint64_t{0});
        g_llmStats.cacheHitTokens =
            doc.value("cacheHitTokens", std::uint64_t{0});
    }
    catch (...) {
    }
}

void saveLlmStatsLocked()
{
    const auto path = tokenStatsPath();
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    auto tmp = path;
    tmp += ".tmp";
    const nlohmann::json doc = {
        {"requests", g_llmStats.requests},
        {"promptTokens", g_llmStats.promptTokens},
        {"completionTokens", g_llmStats.completionTokens},
        {"totalTokens", g_llmStats.totalTokens},
        {"cacheHitTokens", g_llmStats.cacheHitTokens},
    };
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            return;
        }
        out << doc.dump(2);
    }
    std::string error;
    (void)replaceFile(tmp, path, error);
}

std::string formatJsonForLog(std::string_view raw)
{
    std::string formatted;
    try {
        formatted = nlohmann::json::parse(raw).dump(2);
    }
    catch (...) {
        formatted.assign(raw);
    }
    for (std::size_t pos = 0;
         (pos = formatted.find("\\n", pos)) != std::string::npos;)
    {
        formatted.replace(pos, 2, "\n");
        pos += 1;
    }
    return formatted;
}

void logLlmExchangeAndAccumulate(std::string_view tag,
                                 std::string_view requestJson, int status,
                                 std::string_view responseBody,
                                 std::string_view error)
{
    spdlog::info("[llm][{}] Request JSON:\n{}", tag,
                 formatJsonForLog(requestJson));
    if (!error.empty() || status < 200 || status >= 300) {
        spdlog::error("[llm][{}] Response (HTTP {}, error={}):\n{}", tag,
                      status, error, formatJsonForLog(responseBody));
        return;
    }
    spdlog::info("[llm][{}] Response (HTTP {}):\n{}", tag, status,
                 formatJsonForLog(responseBody));
    try {
        const auto doc = nlohmann::json::parse(responseBody);
        if (const auto it = doc.find("usage");
            it != doc.end() && it->is_object())
        {
            const auto cacheHit = static_cast<std::uint64_t>(
                it->value("prompt_cache_hit_tokens", 0.0));
            const auto cacheMiss = static_cast<std::uint64_t>(
                it->value("prompt_cache_miss_tokens", 0.0));
            std::uint64_t prompt =
                static_cast<std::uint64_t>(it->value("prompt_tokens", 0.0));
            if (prompt == 0 && (cacheHit > 0 || cacheMiss > 0)) {
                prompt = cacheHit + cacheMiss;
            }
            const auto completion =
                static_cast<std::uint64_t>(it->value("completion_tokens", 0.0));
            std::uint64_t total =
                static_cast<std::uint64_t>(it->value("total_tokens", 0.0));
            if (total == 0) {
                total = prompt + completion;
            }
            LlmTokenStats snapshot;
            {
                std::lock_guard lock(g_llmStatsMutex);
                ensureLlmStatsLoadedLocked();
                ++g_llmStats.requests;
                g_llmStats.promptTokens += prompt;
                g_llmStats.completionTokens += completion;
                g_llmStats.totalTokens += total;
                g_llmStats.cacheHitTokens += cacheHit;
                saveLlmStatsLocked();
                snapshot = g_llmStats;
            }
            spdlog::info(
                "[llm][{}] Usage: prompt={}, completion={}, total={}, "
                "cache_hit={} | Global: requests={}, prompt={}, completion={}, "
                "total={}, cache_hit={}",
                tag, prompt, completion, total, cacheHit, snapshot.requests,
                snapshot.promptTokens, snapshot.completionTokens,
                snapshot.totalTokens, snapshot.cacheHitTokens);
        }
    }
    catch (...) {
    }
}

class AgentTransport final : public agent_sdk::HttpTransport
{
public:
    explicit AgentTransport(HttpClient &client) : m_client(client)
    {
    }

    agent_sdk::HttpResponse send(const agent_sdk::HttpRequest &request,
                                 const agent_sdk::HttpOptions &options) override
    {
        HttpRequest outgoing{request.url, request.headers, request.body,
                             options.read_timeout};
        auto response = m_client.post(outgoing);
        logLlmExchangeAndAccumulate("chat", outgoing.body,
                                    static_cast<int>(response.status),
                                    response.body, response.error);
        agent_sdk::HttpResponse result;
        result.status = static_cast<int>(response.status);
        result.body = std::move(response.body);
        result.error = std::move(response.error);
        result.transport_ok = result.error.empty();
        return result;
    }

    bool stream(const agent_sdk::HttpRequest &request,
                const agent_sdk::HttpOptions &options,
                const std::function<bool(const char *, std::size_t)> &consume,
                agent_sdk::HttpResponse &result) override
    {
        auto buffered = request;
        try {
            auto body = nlohmann::json::parse(buffered.body);
            body["stream"] = false;
            body.erase("stream_options");
            buffered.body = body.dump();
            result = send(buffered, options);
            if (!result.ok()) {
                return false;
            }
            const auto document = nlohmann::json::parse(result.body);
            const auto &choice = document.at("choices").at(0);
            const auto &message = choice.at("message");
            nlohmann::json delta = nlohmann::json::object();
            for (const auto *key :
                 {"content", "reasoning_content", "tool_calls"})
            {
                if (message.contains(key) && !message.at(key).is_null()) {
                    delta[key] = message.at(key);
                }
            }
            if (delta.contains("tool_calls")) {
                for (std::size_t i = 0; i < delta["tool_calls"].size(); ++i) {
                    delta["tool_calls"][i]["index"] = i;
                }
            }
            const auto finish = choice.contains("finish_reason") &&
                                        choice["finish_reason"].is_string()
                                    ? choice["finish_reason"].get<std::string>()
                                    : "stop";
            const auto frame = nlohmann::json{
                {"choices",
                 nlohmann::json::array({{{"index", 0},
                                         {"delta", std::move(delta)},
                                         {"finish_reason", finish}}})}};
            const auto events =
                "data: " + frame.dump() + "\n\ndata: [DONE]\n\n";
            return consume(events.data(), events.size());
        }
        catch (const std::exception &error) {
            result.error = std::string("invalid LLM response: ") + error.what();
            result.transport_ok = false;
            return false;
        }
    }

private:
    HttpClient &m_client;
};

void trimWhitespace(std::string &text)
{
    // Unicode White_Space in UTF-8.
    static constexpr std::string_view whitespace[] = {
        " ", "\t", "\n",  "\r",  "\v", "\f", "", " ", " ",
        " ", " ",  " ",   " ",   " ",  " ",  " ",  " ", " ",
        " ", " ",  " ", " ", " ",  " ",  "　"};
    bool removed = true;
    while (removed) {
        removed = false;
        for (const auto space : whitespace) {
            if (text.starts_with(space)) {
                text.erase(0, space.size());
                removed = true;
                break;
            }
        }
    }
    removed = true;
    while (removed) {
        removed = false;
        for (const auto space : whitespace) {
            if (text.ends_with(space)) {
                text.erase(text.size() - space.size());
                removed = true;
                break;
            }
        }
    }
}

void replaceAll(std::string &str, const std::string &from,
                const std::string &to)
{
    std::size_t pos = 0;
    while ((pos = str.find(from, pos)) != std::string::npos) {
        str.replace(pos, from.size(), to);
        pos += to.size();
    }
}

std::size_t utf8Length(std::string_view text)
{
    std::size_t count = 0;
    for (unsigned char c : text) {
        if ((c & 0xC0) != 0x80) {
            ++count;
        }
    }
    return count;
}

std::vector<std::string_view> utf8CodePoints(std::string_view text)
{
    std::vector<std::string_view> points;
    for (std::size_t index = 0; index < text.size();) {
        const auto lead = static_cast<unsigned char>(text[index]);
        std::size_t length = 1;
        if ((lead & 0xE0) == 0xC0) {
            length = 2;
        }
        else if ((lead & 0xF0) == 0xE0) {
            length = 3;
        }
        else if ((lead & 0xF8) == 0xF0) {
            length = 4;
        }
        if (index + length > text.size()) {
            length = 1;
        }
        points.push_back(text.substr(index, length));
        index += length;
    }
    return points;
}

std::string lowerLatin(std::string_view word)
{
    std::string result{word};
    for (auto &ch : result) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return result;
}

// The OCR context is only a terminology reference: keep the lines sharing a
// term with the recognised text and drop everything else, so unrelated screen
// content cannot be mistaken for text to process or for instructions.
std::string trimContext(std::string_view text, std::string_view context)
{
    if (context.empty()) {
        return {};
    }
    constexpr std::size_t kMaxContextLines = 16;
    constexpr std::size_t kMaxContextBytes = 1200;

    const auto textPoints = utf8CodePoints(text);
    std::unordered_set<std::string> textBigrams;
    for (std::size_t i = 0; i + 1 < textPoints.size(); ++i) {
        if (static_cast<unsigned char>(textPoints[i][0]) < 0x80 ||
            static_cast<unsigned char>(textPoints[i + 1][0]) < 0x80)
        {
            continue;
        }
        std::string bigram{textPoints[i]};
        bigram += textPoints[i + 1];
        textBigrams.insert(std::move(bigram));
    }
    std::unordered_set<std::string> textWords;
    for (std::size_t i = 0; i < text.size();) {
        if (!std::isalnum(static_cast<unsigned char>(text[i]))) {
            ++i;
            continue;
        }
        std::size_t end = i;
        while (end < text.size() &&
               std::isalnum(static_cast<unsigned char>(text[end])))
        {
            ++end;
        }
        if (end - i >= 3) {
            textWords.insert(lowerLatin(text.substr(i, end - i)));
        }
        i = end;
    }

    const auto isRelevant = [&](std::string_view line) {
        const auto linePoints = utf8CodePoints(line);
        for (std::size_t i = 0; i + 1 < linePoints.size(); ++i) {
            if (static_cast<unsigned char>(linePoints[i][0]) < 0x80 ||
                static_cast<unsigned char>(linePoints[i + 1][0]) < 0x80)
            {
                continue;
            }
            std::string bigram{linePoints[i]};
            bigram += linePoints[i + 1];
            if (textBigrams.contains(bigram)) {
                return true;
            }
        }
        for (std::size_t i = 0; i < line.size();) {
            if (!std::isalnum(static_cast<unsigned char>(line[i]))) {
                ++i;
                continue;
            }
            std::size_t end = i;
            while (end < line.size() &&
                   std::isalnum(static_cast<unsigned char>(line[end])))
            {
                ++end;
            }
            if (end - i >= 3 &&
                textWords.contains(lowerLatin(line.substr(i, end - i))))
            {
                return true;
            }
            i = end;
        }
        return false;
    };

    std::string result;
    std::size_t lines = 0;
    std::size_t index = 0;
    while (index < context.size()) {
        const auto end = context.find('\n', index);
        auto line = context.substr(index, end == std::string_view::npos
                                              ? std::string_view::npos
                                              : end - index);
        index = end == std::string_view::npos ? context.size() : end + 1;

        std::string trimmed{line};
        trimWhitespace(trimmed);
        if (trimmed.empty() || !isRelevant(trimmed)) {
            continue;
        }
        if (lines == kMaxContextLines ||
            result.size() + trimmed.size() + 1 > kMaxContextBytes)
        {
            break;
        }
        if (!result.empty()) {
            result += '\n';
        }
        result += trimmed;
        ++lines;
    }
    return result;
}

std::string summarizeToolArgs(const std::string &toolName,
                              const nlohmann::json &args)
{
    if (!args.is_object() || args.empty()) {
        return {};
    }
    if (toolName == "search_history") {
        const auto query = args.value("query", std::string{});
        if (!query.empty()) {
            return "query=\"" + query + "\"";
        }
        return {};
    }
    if (toolName == "update_config") {
        std::string keys;
        for (auto it = args.begin(); it != args.end(); ++it) {
            if (!keys.empty()) {
                keys += ", ";
            }
            keys += it.key();
        }
        return keys;
    }
    return {};
}

std::string summarizeToolResult(const std::string &toolName,
                                const nlohmann::json &result)
{
    if (!result.is_object()) {
        return {};
    }
    if (!result.value("ok", true)) {
        return result.value("error", std::string{"failed"});
    }
    if (toolName == "search_history" && result.contains("count")) {
        return std::to_string(result.value("count", 0)) + " 条";
    }
    return {};
}
} // namespace

std::expected<ChatResult, std::string>
chat(HttpClient &http, const LlmConfig &config,
     const std::vector<ChatMessage> &messages, const ApplicationApi *api,
     ChatProgressCallback onProgress)
{
    if (config.endpoint.empty() || config.model.empty()) {
        return std::unexpected("LLM endpoint or model is not configured");
    }
    if (messages.empty() || messages.size() > 100) {
        return std::unexpected("chat requires 1 to 100 messages");
    }
    nlohmann::json history = nlohmann::json::array();
    std::size_t total = 0;
    for (const auto &message : messages) {
        if ((message.role != "user" && message.role != "assistant") ||
            message.content.empty() || message.content.size() > 32000 ||
            (total += message.content.size()) > 200000)
        {
            return std::unexpected("invalid chat message");
        }
        if (message.role == "user" && utf8Length(message.content) > 100) {
            return std::unexpected(
                "user message must not exceed 100 characters");
        }
        if (&message != &messages.back()) {
            history.push_back(
                {{"role", message.role}, {"content", message.content}});
        }
    }
    if (messages.back().role != "user") {
        return std::unexpected("last chat message must be from the user");
    }
    try {
        agent_sdk::AgentOptions options;
        options.base_url = config.endpoint;
        options.http.read_timeout = std::chrono::seconds(60);
        if (config.managedLocalService) {
            options.extra_body["chat_template_kwargs"] = {
                {"enable_thinking", false}};
        }
        std::string systemPrompt = config.systemPrompt;
        std::vector<std::shared_ptr<agent_sdk::Tool>> tools;
        bool configUpdated = false;
        if (api) {
            std::string initialState;
            if (const auto state =
                    api->execute("get_app_state", nlohmann::json::object()))
            {
                initialState = state->data.dump();
            }
            if (systemPrompt.empty()) {
                systemPrompt =
                    "You are Zenny's built-in assistant. Your scope is "
                    "strictly "
                    "limited to Zenny itself: answering questions about "
                    "Zenny's features, usage, and local APIs, inspecting or "
                    "modifying Zenny's settings, and searching or reviewing "
                    "the user's voice recognition history. Explicitly refuse "
                    "any request or question unrelated to Zenny (such as "
                    "general knowledge, unrelated coding, writing, or chat), "
                    "and briefly remind the user that you can only help with "
                    "Zenny settings, usage, APIs, and transcription history. "
                    "Use get_app_state to read current settings, "
                    "search_history to inspect or search past voice "
                    "transcriptions (for example, to summarize frequent "
                    "context terms or suggest hotwords), and update_config to "
                    "apply requested changes (such as adding hotwords or "
                    "regexReplacements). Never claim settings were changed "
                    "unless update_config succeeded. "
                    "Zenny also exposes a local HTTP service (default "
                    "http://127.0.0.1:8767, OpenAI-compatible base URL "
                    "http://127.0.0.1:8767/v1; clients requiring an API key "
                    "can use any non-empty placeholder such as 'zenny'): "
                    "GET /v1/models (current ASR model), "
                    "POST /v1/audio/transcriptions (OpenAI-compatible STT, "
                    "multipart/form-data with 'file', optional "
                    "'response_format' json|text|verbose_json, optional "
                    "'language'), "
                    "POST /v1/audio/speech (OpenAI-compatible TTS, "
                    "application/json with 'input', optional 'voice', "
                    "'response_format' pcm|wav|mp3, 'speed' 0.25-4.0), "
                    "POST /v1/ocr or /v1/images/ocr (OCR), and native "
                    "endpoints under /api/* (discoverable via GET /api/tools).";
            }
            if (!initialState.empty()) {
                systemPrompt += " Current state: " + initialState;
            }
            tools.push_back(agent_sdk::makeTool(
                "get_app_state",
                "Read Zenny's current settings and application state.",
                agent_sdk::make_schema({}, {}),
                [api](const nlohmann::json &) -> nlohmann::json {
                    auto res =
                        api->execute("get_app_state", nlohmann::json::object());
                    if (!res) {
                        return {{"ok", false}, {"error", res.error()}};
                    }
                    return {{"ok", true}, {"state", res->data}};
                }));
            const nlohmann::json historySchema = {
                {"type", "object"},
                {"properties",
                 {{"query", {{"type", "string"}}},
                  {"offset", {{"type", "integer"}, {"minimum", 0}}},
                  {"limit",
                   {{"type", "integer"}, {"minimum", 1}, {"maximum", 200}}}}},
                {"additionalProperties", false}};
            tools.push_back(agent_sdk::makeTool(
                "search_history",
                "Search or browse Zenny's voice recognition history (newest "
                "first). Omit or pass an empty query to list recent entries.",
                historySchema,
                [api](const nlohmann::json &args) -> nlohmann::json {
                    auto res = api->execute("search_history", args);
                    if (!res) {
                        return {{"ok", false}, {"error", res.error()}};
                    }
                    return {{"ok", true}, {"history", res->data}};
                }));
            const nlohmann::json configSchema = {
                {"type", "object"},
                {"properties",
                 {{"language",
                   {{"type", "string"}, {"enum", {"system", "zh", "en"}}}},
                  {"theme",
                   {{"type", "string"}, {"enum", {"system", "light", "dark"}}}},
                  {"activeMode",
                   {{"type", "string"},
                    {"enum", {"asr_only", "asr_llm", "asr_llm_ocr"}}}},
                  {"triggerHotkey", {{"type", "string"}}},
                  {"modeSwitchHotkey", {{"type", "string"}}},
                  {"revisionHotkey", {{"type", "string"}}},
                  {"stopAsrHotkey", {{"type", "string"}}},
                  {"stopLlmHotkey", {{"type", "string"}}},
                  {"stopOcrLlmHotkey", {{"type", "string"}}},
                  {"useClipboard", {{"type", "boolean"}}},
                  {"copyToClipboard", {{"type", "boolean"}}},
                  {"restoreClipboard", {{"type", "boolean"}}},
                  {"startMinimized", {{"type", "boolean"}}},
                  {"ocrEnglishWordsOnly", {{"type", "boolean"}}},
                  {"pasteDelayMs",
                   {{"type", "integer"}, {"minimum", 0}, {"maximum", 5000}}},
                  {"overlayOpacity",
                   {{"type", "number"}, {"minimum", 0.1}, {"maximum", 1.0}}},
                  {"asrProviderId", {{"type", "string"}}},
                  {"llmProviderId", {{"type", "string"}}},
                  {"llmSystemPrompt", {{"type", "string"}}},
                  {"llmUserPrompt", {{"type", "string"}}},
                  {"ttsProvider",
                   {{"type", "string"}, {"enum", {"edge", "melo"}}}},
                  {"ttsEdgeVoice", {{"type", "string"}}},
                  {"hotwords",
                   {{"type", "array"}, {"items", {{"type", "string"}}}}},
                  {"regexReplacements",
                   {{"type", "array"},
                    {"items",
                     {{"type", "object"},
                      {"properties",
                       {{"pattern", {{"type", "string"}}},
                        {"replacement", {{"type", "string"}}}}},
                      {"required", {"pattern", "replacement"}},
                      {"additionalProperties", false}}}}}}},
                {"additionalProperties", false}};
            tools.push_back(agent_sdk::makeTool(
                "update_config",
                "Update one or more Zenny settings. Only change settings "
                "explicitly requested by the user.",
                configSchema,
                [api,
                 &configUpdated](const nlohmann::json &args) -> nlohmann::json {
                    auto res = api->execute("update_config", args);
                    if (!res) {
                        return {{"ok", false}, {"error", res.error()}};
                    }
                    configUpdated = true;
                    return {{"ok", true},
                            {"message", res->message},
                            {"state", res->data}};
                }));
        }
        agent_sdk::Agent agent(agent_sdk::LlmProvider::OPENAI_COMPATIBLE,
                               config.model, systemPrompt, std::move(tools),
                               options, config.apiKey,
                               std::make_unique<AgentTransport>(http));
        agent.setHistory("request", history);
        agent_sdk::AgentResult result;
        if (onProgress) {
            result = agent.runStream(
                "request", messages.back().content,
                [&onProgress](const agent_sdk::StreamChunk &chunk) {
                    if (chunk.type == agent_sdk::StreamChunk::TOOL_CALL) {
                        const auto toolName =
                            chunk.data.value("tool_name", std::string{});
                        const auto args = chunk.data.value(
                            "arguments", nlohmann::json::object());
                        onProgress(ChatProgressEvent{
                            ChatProgressEvent::Kind::ToolCall, toolName,
                            summarizeToolArgs(toolName, args), true});
                    }
                    else if (chunk.type ==
                             agent_sdk::StreamChunk::TOOL_RESULT) {
                        const auto toolName =
                            chunk.data.value("tool_name", std::string{});
                        const auto toolRes = chunk.data.value(
                            "result", nlohmann::json::object());
                        const bool ok = toolRes.is_object()
                                            ? toolRes.value("ok", true)
                                            : true;
                        onProgress(ChatProgressEvent{
                            ChatProgressEvent::Kind::ToolResult, toolName,
                            summarizeToolResult(toolName, toolRes), ok});
                    }
                });
        }
        else {
            result = agent.run("request", messages.back().content);
        }
        if (!result.ok()) {
            return std::unexpected(result.error ? result.error->message
                                                : "LLM request failed");
        }
        auto text = std::move(result.text);
        if (const auto end = text.find("</think>"); end != std::string::npos) {
            text.erase(0, end + 8);
        }
        trimWhitespace(text);
        if (text.empty() && configUpdated) {
            text = "已更新配置。";
        }
        return ChatResult{std::move(text), configUpdated};
    }

    catch (const std::exception &error) {
        return std::unexpected(std::string("LLM response error: ") +
                               error.what());
    }
}

LlmTokenStats llmTokenStats()
{
    std::lock_guard lock(g_llmStatsMutex);
    ensureLlmStatsLoadedLocked();
    return g_llmStats;
}

void resetLlmTokenStats()
{
    std::lock_guard lock(g_llmStatsMutex);
    g_llmStats = {};
    g_llmStatsLoaded = true;
    saveLlmStatsLocked();
}

std::expected<LlmOutput, std::string>
polishText(HttpClient &http, const LlmConfig &config, const std::string &text,
           const std::string &context, const std::string &hotwords)
{
    if (text.empty()) {
        return std::unexpected("text is empty");
    }
    if (config.endpoint.empty() || config.model.empty()) {
        return std::unexpected("LLM endpoint or model is not configured");
    }
    const auto trimmedContext = trimContext(text, context);
    auto prompt = [&](std::string value) {
        replaceAll(value, "{{input}}", text);
        replaceAll(value, "{{context}}", trimmedContext);
        replaceAll(value, "{{hotwords}}", hotwords);
        return value;
    };
    try {
        nlohmann::json payload = {
            {"model", config.model},
            {"stream", false},
            {"temperature", 0.1},
            {"reasoning_effort", "low"},
            {"messages", nlohmann::json::array(
                             {{{"role", "system"},
                               {"content", prompt(config.systemPrompt)}},
                              {{"role", "user"},
                               {"content", prompt(config.userPrompt)}}})}};
        if (config.managedLocalService) {
            payload["chat_template_kwargs"] = {{"enable_thinking", false}};
        }
        HttpRequest request;
        request.url = config.endpoint;
        request.body = payload.dump();
        request.timeout = std::chrono::seconds(60);
        request.headers["Content-Type"] = "application/json";
        const auto &key = config.apiKey;
        if (!key.empty()) {
            request.headers["Authorization"] = "Bearer " + key;
        }
        const auto response = http.post(request);
        logLlmExchangeAndAccumulate("polish", request.body,
                                    static_cast<int>(response.status),
                                    response.body, response.error);
        if (!response.error.empty() || response.status < 200 ||
            response.status >= 300)
        {
            return std::unexpected("LLM request failed (HTTP " +
                                   std::to_string(response.status) +
                                   "): " + response.error);
        }
        const auto document = nlohmann::json::parse(response.body);
        auto result = document.at("choices")
                          .at(0)
                          .at("message")
                          .at("content")
                          .get<std::string>();
        const auto think = result.find("</think>");
        if (think != std::string::npos) {
            result.erase(0, think + 8);
        }
        const auto first = result.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) {
            result.clear();
        }
        else {
            result = result.substr(first, result.find_last_not_of(" \t\r\n") -
                                              first + 1);
        }
        trimWhitespace(result);
        if (result.size() >= 2 && result.front() == '"' && result.back() == '"')
        {
            result = result.substr(1, result.size() - 2);
            trimWhitespace(result);
        }
        LlmOutput output{std::move(result), std::nullopt};
        if (auto it = document.find("usage");
            it != document.end() && it->is_object())
        {
            output.usage = LlmUsage{it->value("prompt_cache_hit_tokens", 0.0),
                                    it->value("prompt_cache_miss_tokens", 0.0),
                                    it->value("completion_tokens", 0.0),
                                    it->value("total_tokens", 0.0)};
        }
        return output;
    }
    catch (const std::exception &error) {
        return std::unexpected(std::string("LLM response error: ") +
                               error.what());
    }
}
} // namespace zenny::core
