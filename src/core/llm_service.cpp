#include "llm_service.h"
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace zenny::core
{
namespace
{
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
} // namespace

std::expected<std::string, std::string>
chat(HttpClient &http, const LlmConfig &config,
     const std::vector<ChatMessage> &messages)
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
        history.push_back(
            {{"role", message.role}, {"content", message.content}});
    }
    try {
        nlohmann::json payload = {{"model", config.model},
                                  {"stream", false},
                                  {"messages", std::move(history)}};
        if (config.managedLocalService) {
            payload["chat_template_kwargs"] = {{"enable_thinking", false}};
        }
        HttpRequest request;
        request.url = config.endpoint;
        request.body = payload.dump();
        request.timeout = std::chrono::seconds(60);
        request.headers["Content-Type"] = "application/json";
        if (!config.apiKey.empty()) {
            request.headers["Authorization"] = "Bearer " + config.apiKey;
        }
        const auto response = http.post(request);
        if (!response.error.empty() || response.status < 200 ||
            response.status >= 300)
        {
            return std::unexpected("LLM request failed (HTTP " +
                                   std::to_string(response.status) +
                                   "): " + response.error);
        }
        auto text = nlohmann::json::parse(response.body)
                        .at("choices")
                        .at(0)
                        .at("message")
                        .at("content")
                        .get<std::string>();
        if (const auto end = text.find("</think>"); end != std::string::npos) {
            text.erase(0, end + 8);
        }
        trimWhitespace(text);
        return text;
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
