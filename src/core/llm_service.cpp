#include "llm_service.h"
#define AGENT_SDK_CORE_ONLY
#include <httplib.h>
#undef ERROR
#include <agent_sdk.hpp>
#include <iostream>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace zenny::core
{
namespace
{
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
} // namespace

std::expected<ChatResult, std::string>
chat(HttpClient &http, const LlmConfig &config,
     const std::vector<ChatMessage> &messages, const ApplicationApi *api)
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
        auto result = agent.run("request", messages.back().content);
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
    auto prompt = [&](std::string value) {
        replaceAll(value, "{{input}}", text);
        replaceAll(value, "{{context}}", context);
        replaceAll(value, "{{hotwords}}", hotwords);
        return value;
    };
    try {
        const auto resolvedSystemPrompt = prompt(config.systemPrompt);
        const auto resolvedUserPrompt = prompt(config.userPrompt);
        std::cout << "[llm] Model: " << config.model << "\n[llm] Context: "
                  << (context.empty() ? std::string("(empty)") : context)
                  << "\n[llm] System prompt: " << resolvedSystemPrompt
                  << "\n[llm] User prompt: " << resolvedUserPrompt << std::endl;
        nlohmann::json payload = {
            {"model", config.model},
            {"stream", false},
            {"temperature", 0.1},
            {"reasoning_effort", "low"},
            {"messages",
             nlohmann::json::array(
                 {{{"role", "system"}, {"content", resolvedSystemPrompt}},
                  {{"role", "user"}, {"content", resolvedUserPrompt}}})}};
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
        std::cout << "[llm] Response: " << result << std::endl;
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
