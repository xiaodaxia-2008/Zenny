#include "llm_service.h"
#include "app_data_dir.h"
#include "config_store.h"
#include "file_replace.h"
#include "shell_tool.h"
#include "subtitle_text.h"
#define AGENT_SDK_ENABLE_MULTIMODAL
#define AGENT_SDK_ENABLE_MCP
#define AGENT_SDK_CORE_ONLY
#include <httplib.h>
#undef ERROR
#include <agent_sdk.hpp>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <random>
#include <set>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <string>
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
                                 std::string_view error,
                                 ChatUsage *callUsage = nullptr)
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
        std::uint64_t cacheHit = 0;
        std::uint64_t prompt = 0;
        std::uint64_t completion = 0;
        std::uint64_t total = 0;
        bool hasUsage = false;
        if (const auto it = doc.find("usage");
            it != doc.end() && it->is_object())
        {
            hasUsage = true;
            cacheHit = static_cast<std::uint64_t>(
                it->value("prompt_cache_hit_tokens", 0.0));
            if (cacheHit == 0) {
                if (const auto dit = it->find("prompt_tokens_details");
                    dit != it->end() && dit->is_object())
                {
                    cacheHit = static_cast<std::uint64_t>(
                        dit->value("cached_tokens", 0.0));
                }
            }
            const auto cacheMiss = static_cast<std::uint64_t>(
                it->value("prompt_cache_miss_tokens", 0.0));
            prompt =
                static_cast<std::uint64_t>(it->value("prompt_tokens", 0.0));
            if (prompt == 0 && (cacheHit > 0 || cacheMiss > 0)) {
                prompt = cacheHit + cacheMiss;
            }
            completion =
                static_cast<std::uint64_t>(it->value("completion_tokens", 0.0));
            total = static_cast<std::uint64_t>(it->value("total_tokens", 0.0));
            if (total == 0) {
                total = prompt + completion;
            }
        }
        else if (const auto mit = doc.find("usageMetadata");
                 mit != doc.end() && mit->is_object())
        {
            hasUsage = true;
            prompt =
                static_cast<std::uint64_t>(mit->value("promptTokenCount", 0.0));
            completion = static_cast<std::uint64_t>(
                mit->value("candidatesTokenCount", 0.0));
            cacheHit = static_cast<std::uint64_t>(
                mit->value("cachedContentTokenCount", 0.0));
            total =
                static_cast<std::uint64_t>(mit->value("totalTokenCount", 0.0));
            if (total == 0) {
                total = prompt + completion;
            }
        }
        if (hasUsage) {
            if (callUsage) {
                callUsage->inputTokens += prompt;
                callUsage->outputTokens += completion;
                callUsage->cachedTokens += cacheHit;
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

namespace
{
bool isGeminiApiFormat(const LlmConfig &config)
{
    if (config.apiFormat == "gemini") {
        return true;
    }
    if (config.apiFormat == "openai") {
        return false;
    }
    return config.endpoint.find("generativelanguage.googleapis.com") !=
           std::string::npos;
}

std::string geminiBaseUrl(const std::string &endpoint)
{
    std::string url = endpoint;
    if (const auto q = url.find('?'); q != std::string::npos) {
        url.erase(q);
    }
    while (!url.empty() && url.back() == '/') {
        url.pop_back();
    }
    if (const auto pos = url.find("/openai/"); pos != std::string::npos) {
        url.erase(pos);
    }
    else if (url.ends_with("/openai")) {
        url.erase(url.size() - 7);
    }
    if (const auto pos = url.find("/models/"); pos != std::string::npos) {
        url.erase(pos);
    }
    while (!url.empty() && url.back() == '/') {
        url.pop_back();
    }
    return url;
}

std::string toGeminiNonStreamUrl(const std::string &url)
{
    std::string out = url;
    if (const auto pos = out.find(":streamGenerateContent");
        pos != std::string::npos)
    {
        out.replace(pos, std::strlen(":streamGenerateContent"),
                    ":generateContent");
    }
    if (const auto q = out.find('?'); q != std::string::npos) {
        const std::string query = out.substr(q + 1);
        out.erase(q);
        std::string filtered;
        std::size_t start = 0;
        while (start <= query.size()) {
            const auto amp = query.find('&', start);
            const auto part = amp == std::string::npos
                                  ? query.substr(start)
                                  : query.substr(start, amp - start);
            if (!part.empty() && !part.starts_with("alt=")) {
                if (!filtered.empty()) {
                    filtered.push_back('&');
                }
                filtered += part;
            }
            if (amp == std::string::npos) {
                break;
            }
            start = amp + 1;
        }
        if (!filtered.empty()) {
            out += "?" + filtered;
        }
    }
    return out;
}

void stripUnsupportedGeminiSchemaFields(nlohmann::json &node)
{
    if (node.is_object()) {
        node.erase("additionalProperties");
        node.erase("$schema");
        for (auto &[key, value] : node.items()) {
            (void)key;
            stripUnsupportedGeminiSchemaFields(value);
        }
    }
    else if (node.is_array()) {
        for (auto &item : node) {
            stripUnsupportedGeminiSchemaFields(item);
        }
    }
}

std::string sanitizeGeminiRequestBody(const std::string &body)
{
    try {
        auto doc = nlohmann::json::parse(body);
        if (auto it = doc.find("tools"); it != doc.end() && it->is_array()) {
            for (auto &tool : *it) {
                if (!tool.is_object()) {
                    continue;
                }
                for (const char *declKey :
                     {"functionDeclarations", "function_declarations"})
                {
                    if (auto dit = tool.find(declKey);
                        dit != tool.end() && dit->is_array())
                    {
                        for (auto &decl : *dit) {
                            if (decl.is_object() && decl.contains("parameters"))
                            {
                                stripUnsupportedGeminiSchemaFields(
                                    decl["parameters"]);
                            }
                        }
                    }
                }
            }
        }
        return doc.dump();
    }
    catch (...) {
        return body;
    }
}
} // namespace

class AgentTransport final : public agent_sdk::HttpTransport
{
public:
    explicit AgentTransport(HttpClient &client, bool isGemini = false,
                            std::shared_ptr<ChatUsage> callUsage = {})
        : m_client(client), m_isGemini(isGemini),
          m_callUsage(std::move(callUsage))
    {
    }

    agent_sdk::HttpResponse send(const agent_sdk::HttpRequest &request,
                                 const agent_sdk::HttpOptions &options) override
    {
        const std::string body =
            m_isGemini ? sanitizeGeminiRequestBody(request.body) : request.body;
        HttpRequest outgoing{request.url, request.headers, body,
                             options.read_timeout};
        auto response = m_client.post(outgoing);
        logLlmExchangeAndAccumulate(
            "chat", outgoing.body, static_cast<int>(response.status),
            response.body, response.error, m_callUsage.get());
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
        if (m_isGemini) {
            buffered.url = toGeminiNonStreamUrl(buffered.url);
            result = send(buffered, options);
            if (!result.ok()) {
                return false;
            }
            // SSE frames require a single-line JSON payload; pretty-printed
            // responses from :generateContent would split after the first line.
            std::string compactBody = result.body;
            try {
                compactBody = nlohmann::json::parse(result.body).dump();
            }
            catch (...) {
            }
            const auto events = "data: " + compactBody + "\n\ndata: [DONE]\n\n";
            return consume(events.data(), events.size());
        }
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
    bool m_isGemini = false;
    std::shared_ptr<ChatUsage> m_callUsage;
};

void trimWhitespace(std::string &text)
{
    // Unicode White_Space in UTF-8. Use hex escapes so invisible code points
    // cannot be stripped into empty strings (which would loop forever).
    static constexpr std::string_view whitespace[] = {
        " ",
        "\t",
        "\n",
        "\r",
        "\v",
        "\f",
        "\xC2\x85",     // U+0085 NEXT LINE
        "\xC2\xA0",     // U+00A0 NO-BREAK SPACE
        "\xE1\x9A\x80", // U+1680 OGHAM SPACE MARK
        "\xE2\x80\x80", // U+2000 EN QUAD
        "\xE2\x80\x81", // U+2001 EM QUAD
        "\xE2\x80\x82", // U+2002 EN SPACE
        "\xE2\x80\x83", // U+2003 EM SPACE
        "\xE2\x80\x84", // U+2004 THREE-PER-EM SPACE
        "\xE2\x80\x85", // U+2005 FOUR-PER-EM SPACE
        "\xE2\x80\x86", // U+2006 SIX-PER-EM SPACE
        "\xE2\x80\x87", // U+2007 FIGURE SPACE
        "\xE2\x80\x88", // U+2008 PUNCTUATION SPACE
        "\xE2\x80\x89", // U+2009 THIN SPACE
        "\xE2\x80\x8A", // U+200A HAIR SPACE
        "\xE2\x80\xA8", // U+2028 LINE SEPARATOR
        "\xE2\x80\xA9", // U+2029 PARAGRAPH SEPARATOR
        "\xE2\x80\xAF", // U+202F NARROW NO-BREAK SPACE
        "\xE2\x81\x9F", // U+205F MEDIUM MATHEMATICAL SPACE
        "\xE3\x80\x80", // U+3000 IDEOGRAPHIC SPACE
    };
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

// The context is a terminology reference only. Keep it short and deduplicated
// so unrelated screen content is not mistaken for text to process, but never
// drop terms just because the recogniser misheard them: fixing those terms is
// the whole point of the context.
std::string trimContext(std::string_view context)
{
    constexpr std::size_t kMaxLines = 24;
    constexpr std::size_t kMaxTokens = 160;
    constexpr std::size_t kMaxBytes = 1600;
    constexpr std::size_t kMaxLineBytes = 80;

    std::string result;
    std::unordered_set<std::string> seen;
    const auto append = [&](std::string_view piece) {
        if (piece.empty() || piece.size() > kMaxLineBytes) {
            return true;
        }
        std::string key{piece};
        if (!seen.insert(std::move(key)).second) {
            return true;
        }
        if (result.size() + piece.size() + 1 > kMaxBytes) {
            return false;
        }
        if (!result.empty()) {
            result += ' ';
        }
        result += piece;
        return true;
    };

    if (context.find('\n') == std::string_view::npos) {
        // A space separated term list from the UIA/OCR extractor.
        std::size_t tokens = 0;
        std::size_t index = 0;
        while (index < context.size() && tokens < kMaxTokens) {
            const auto end = context.find(' ', index);
            auto token = context.substr(index, end == std::string_view::npos
                                                   ? std::string_view::npos
                                                   : end - index);
            index = end == std::string_view::npos ? context.size() : end + 1;
            std::string trimmed{token};
            trimWhitespace(trimmed);
            if (trimmed.empty()) {
                continue;
            }
            if (!append(trimmed)) {
                break;
            }
            ++tokens;
        }
        return result;
    }

    std::size_t lines = 0;
    std::size_t index = 0;
    while (index < context.size() && lines < kMaxLines) {
        const auto end = context.find('\n', index);
        auto line = context.substr(index, end == std::string_view::npos
                                              ? std::string_view::npos
                                              : end - index);
        index = end == std::string_view::npos ? context.size() : end + 1;

        std::string trimmed{line};
        trimWhitespace(trimmed);
        if (trimmed.empty() || !append(trimmed)) {
            break;
        }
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
    if (toolName == "run_shell") {
        const auto command = args.value("command", std::string{});
        if (!command.empty()) {
            return command.size() > 120 ? command.substr(0, 120) + "..."
                                        : command;
        }
        return {};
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
    if (toolName == "run_shell") {
        if (result.value("timedOut", false)) {
            return "timeout";
        }
        if (result.contains("exitCode") &&
            result.at("exitCode").is_number_integer())
        {
            return "exit " + std::to_string(result.at("exitCode").get<int>());
        }
    }
    return {};
}

// One per run: OpenCode routes a conversation and its prompt cache by it.
const std::string &clientSessionId()
{
    static const std::string id = [] {
        std::random_device random;
        constexpr char kHex[] = "0123456789abcdef";
        std::string value{"ses_"};
        for (int i = 0; i < 16; ++i) {
            const unsigned int byte = random() & 0xFFu;
            value += kHex[byte >> 4];
            value += kHex[byte & 0xF];
        }
        return value;
    }();
    return id;
}

// What the providers ask of clients beyond the protocol: a name of our own,
// and for OpenCode a stable session with every request
// (https://opencode.ai/docs/console/go/).
std::map<std::string, std::string> providerHeaders(const std::string &endpoint)
{
    std::map<std::string, std::string> headers;
    headers["User-Agent"] = "ZenVox/" ZENNY_CORE_VERSION;
    if (endpoint.find("opencode.ai") != std::string::npos) {
        headers["x-opencode-session"] = clientSessionId();
    }
    return headers;
}
} // namespace

std::vector<McpServerConfig> parseMcpServers(const nlohmann::json &servers)
{
    std::vector<McpServerConfig> result;
    if (!servers.is_array()) {
        return result;
    }
    for (const auto &item : servers) {
        if (!item.is_object()) {
            continue;
        }
        McpServerConfig server;
        server.name = item.value("name", std::string{});
        server.transport = item.value("transport", std::string{"stdio"});
        if (server.transport == "streamable_http" ||
            server.transport == "streamable-http")
        {
            server.transport = "http";
        }
        else if (server.transport == "legacy_sse" ||
                 server.transport == "legacy-sse")
        {
            server.transport = "sse";
        }
        server.enabled = item.value("enabled", true);
        server.command = item.value("command", std::string{});
        if (item.contains("args") && item.at("args").is_array()) {
            for (const auto &arg : item.at("args")) {
                if (arg.is_string()) {
                    server.args.push_back(arg.get<std::string>());
                }
            }
        }
        if (item.contains("env") && item.at("env").is_object()) {
            for (const auto &[key, value] : item.at("env").items()) {
                if (value.is_string()) {
                    server.env[key] = value.get<std::string>();
                }
            }
        }
        server.cwd = item.value("cwd", std::string{});
        server.url = item.value("url", std::string{});
        if (item.contains("headers") && item.at("headers").is_object()) {
            for (const auto &[key, value] : item.at("headers").items()) {
                if (value.is_string()) {
                    server.headers[key] = value.get<std::string>();
                }
            }
        }
        result.push_back(std::move(server));
    }
    return result;
}

ChatOptions chatOptionsFromSettings(const nlohmann::json &settings)
{
    ChatOptions options;
    if (!settings.is_object()) {
        return options;
    }
    options.zennyTools = settings.value("assistantZennyTools", true);
    options.shellTool = settings.value("assistantShellTool", false);
    options.reasoningEffort =
        settings.value("assistantReasoningEffort", std::string{"default"});
    options.requireShellApproval =
        settings.value("assistantShellApproval", std::string{"ask"}) !=
        "always";
    options.mcpServers =
        parseMcpServers(settings.value("mcpServers", nlohmann::json::array()));
    options.maxIterations =
        std::clamp(settings.value("assistantMaxIterations", 50), 1, 200);
    return options;
}

std::expected<ChatResult, std::string>
chat(HttpClient &http, const LlmConfig &config,
     const std::vector<ChatMessage> &messages, const ApplicationApi *api,
     ChatProgressCallback onProgress, const ChatOptions &chatOptions)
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
        std::size_t imageBytes = 0;
        if (message.imagesBase64.size() > 4) {
            return std::unexpected("a message can carry at most 4 images");
        }
        for (const auto &image : message.imagesBase64) {
            if (image.empty() || image.size() > 24ULL * 1024ULL * 1024ULL) {
                return std::unexpected("invalid chat image attachment");
            }
            imageBytes += image.size();
        }
        if (imageBytes > 32ULL * 1024ULL * 1024ULL) {
            return std::unexpected("chat image attachments are too large");
        }
        if ((message.role != "user" && message.role != "assistant") ||
            message.content.empty() || message.content.size() > 32000 ||
            (total += message.content.size()) > 200000)
        {
            return std::unexpected("invalid chat message");
        }
        if (&message != &messages.back()) {
            nlohmann::json entry = {{"role", message.role},
                                    {"content", message.content}};
            if (!message.imagesBase64.empty()) {
                nlohmann::json blocks = nlohmann::json::array();
                blocks.push_back({{"type", "text"}, {"text", message.content}});
                for (const auto &image : message.imagesBase64) {
                    blocks.push_back(
                        {{"type", "image_url"},
                         {"image_url",
                          {{"url", "data:image/png;base64," + image}}}});
                }
                entry["content"] = std::move(blocks);
            }
            history.push_back(std::move(entry));
        }
    }
    if (messages.back().role != "user") {
        return std::unexpected("last chat message must be from the user");
    }
    try {
        const bool useGemini = isGeminiApiFormat(config);
        agent_sdk::AgentOptions options;
        options.base_url =
            useGemini ? geminiBaseUrl(config.endpoint) : config.endpoint;
        options.extra_headers = providerHeaders(config.endpoint);
        options.http.read_timeout = std::chrono::seconds(60);
        options.max_iterations = std::clamp(chatOptions.maxIterations, 1, 200);
        if (!useGemini && config.managedLocalService) {
            options.extra_body["chat_template_kwargs"] = {
                {"enable_thinking", false}};
        }
        if (!useGemini && !chatOptions.reasoningEffort.empty() &&
            chatOptions.reasoningEffort != "default")
        {
            options.extra_body["reasoning_effort"] =
                chatOptions.reasoningEffort;
        }
        std::string systemPrompt = config.systemPrompt;
        if (systemPrompt.empty()) {
            systemPrompt = "You are a helpful assistant.";
        }
        std::vector<std::shared_ptr<agent_sdk::Tool>> tools;
        std::set<std::string> toolNames;
        const auto addTool = [&](std::shared_ptr<agent_sdk::Tool> tool) {
            if (!tool) {
                return;
            }
            const auto name = tool->getName();
            if (!toolNames.insert(name).second) {
                spdlog::warn("[chat] Duplicate tool name '{}' ignored", name);
                return;
            }
            tools.push_back(std::move(tool));
        };
        bool configUpdated = false;
        if (api && chatOptions.zennyTools) {
            addTool(agent_sdk::makeTool(
                "get_app_state",
                "Read ZenVox's general settings, such as the current mode, "
                "hotkeys, and speech options.",
                agent_sdk::make_schema({}, {}),
                [api](const nlohmann::json &) -> nlohmann::json {
                    auto res =
                        api->execute("get_app_state", nlohmann::json::object());
                    if (!res) {
                        return {{"ok", false}, {"error", res.error()}};
                    }
                    return {{"ok", true},
                            {"state", assistantConfigState(res->data)}};
                }));
            const nlohmann::json historySchema = {
                {"type", "object"},
                {"properties",
                 {{"query", {{"type", "string"}}},
                  {"offset", {{"type", "integer"}, {"minimum", 0}}},
                  {"limit",
                   {{"type", "integer"}, {"minimum", 1}, {"maximum", 200}}}}},
                {"additionalProperties", false}};
            addTool(agent_sdk::makeTool(
                "search_history",
                "Search or browse ZenVox's voice recognition history (newest "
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
                  {"revisionHotkey", {{"type", "string"}}},
                  {"screenshotHotkey", {{"type", "string"}}},
                  {"useClipboard", {{"type", "boolean"}}},
                  {"copyToClipboard", {{"type", "boolean"}}},
                  {"restoreClipboard", {{"type", "boolean"}}},
                  {"startMinimized", {{"type", "boolean"}}},
                  {"preferAccessibilityOverOcr", {{"type", "boolean"}}},
                  {"ocrEnglishWordsOnly", {{"type", "boolean"}}},
                  {"pasteDelayMs",
                   {{"type", "integer"}, {"minimum", 0}, {"maximum", 5000}}},
                  {"overlayOpacity",
                   {{"type", "number"}, {"minimum", 0.1}, {"maximum", 1.0}}},
                  {"asrProviderId", {{"type", "string"}}},
                  {"llmProviderId", {{"type", "string"}}},
                  {"llmSystemPrompt", {{"type", "string"}}},
                  {"llmUserPrompt", {{"type", "string"}}},
                  {"llmHistoryRounds",
                   {{"type", "integer"}, {"minimum", 0}, {"maximum", 100}}},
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
            addTool(agent_sdk::makeTool(
                "update_config",
                "Update one or more ZenVox settings. Only change settings "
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
                            {"state", assistantConfigState(res->data)}};
                }));
        }
        if (chatOptions.shellTool) {
            const nlohmann::json shellSchema = {
                {"type", "object"},
                {"properties",
                 {{"command",
                   {{"type", "string"},
                    {"description", "Shell command to execute."}}},
                  {"cwd",
                   {{"type", "string"},
                    {"description",
                     "Working directory (defaults to the user home "
                     "directory)."}}},
                  {"timeoutMs",
                   {{"type", "integer"},
                    {"minimum", 1000},
                    {"maximum", 120000},
                    {"description",
                     "Timeout in milliseconds (default 30000)."}}}}},
                {"required", {"command"}},
                {"additionalProperties", false}};
            addTool(agent_sdk::makeTool(
                "run_shell",
                "Execute a shell command on the local machine and return its "
                "exit code, stdout and stderr. Commands are non-interactive "
                "and time out after the configured timeout (default 30 "
                "seconds). On Windows commands run in PowerShell; on Linux "
                "and macOS they run in /bin/sh.",
                shellSchema,
                [chatOptions](const nlohmann::json &args) -> nlohmann::json {
                    const std::string command =
                        args.is_object() && args.contains("command") &&
                                args.at("command").is_string()
                            ? args.at("command").get<std::string>()
                            : std::string{};
                    if (command.empty()) {
                        return {{"ok", false},
                                {"error", "command is required"}};
                    }
                    if (command.size() > 32000) {
                        return {{"ok", false},
                                {"error", "command is too long"}};
                    }
                    if (chatOptions.requireShellApproval) {
                        if (!chatOptions.approveShellCommand) {
                            return {
                                {"ok", false},
                                {"error", "shell command requires approval"}};
                        }
                        if (!chatOptions.approveShellCommand(command)) {
                            return {{"ok", false},
                                    {"error",
                                     "shell command was rejected by the user"}};
                        }
                    }
                    ShellCommandOptions shellOptions;
                    if (args.is_object() && args.contains("cwd") &&
                        args.at("cwd").is_string())
                    {
                        shellOptions.workingDirectory =
                            args.at("cwd").get<std::string>();
                    }
                    if (shellOptions.workingDirectory.empty()) {
                        const char *home = std::getenv("USERPROFILE");
                        if (!home || !*home) {
                            home = std::getenv("HOME");
                        }
                        if (home && *home) {
                            shellOptions.workingDirectory = home;
                        }
                    }
                    std::error_code ec;
                    if (!shellOptions.workingDirectory.empty() &&
                        !std::filesystem::is_directory(
                            shellOptions.workingDirectory, ec))
                    {
                        return {{"ok", false},
                                {"error",
                                 "working directory does not exist: " +
                                     shellOptions.workingDirectory.string()}};
                    }
                    if (args.is_object() && args.contains("timeoutMs") &&
                        args.at("timeoutMs").is_number_integer())
                    {
                        shellOptions.timeoutMs = std::clamp(
                            args.at("timeoutMs").get<int>(), 1000, 120000);
                    }
                    const auto outcome = runShellCommand(command, shellOptions);
                    if (!outcome.launched) {
                        return {{"ok", false},
                                {"error", outcome.error.empty()
                                              ? std::string("failed to start "
                                                            "shell")
                                              : outcome.error}};
                    }
                    return {{"ok", true},
                            {"exitCode", outcome.exitCode},
                            {"stdout", outcome.stdoutText},
                            {"stderr", outcome.stderrText},
                            {"timedOut", outcome.timedOut},
                            {"truncated", outcome.truncated}};
                }));
        }
        std::vector<std::shared_ptr<agent_sdk::mcp::McpClient>> mcpClients;
        for (const auto &server : chatOptions.mcpServers) {
            if (!server.enabled) {
                continue;
            }
            try {
                std::shared_ptr<agent_sdk::mcp::McpClient> client;
                if (server.transport == "stdio") {
                    if (server.command.empty()) {
                        spdlog::warn("[mcp] Server '{}' has no command",
                                     server.name);
                        continue;
                    }
                    agent_sdk::mcp::StdioMcpOptions mcpOptions;
                    mcpOptions.command = server.command;
                    mcpOptions.args = server.args;
                    mcpOptions.env = server.env;
                    mcpOptions.working_directory = server.cwd;
                    client =
                        agent_sdk::mcp::McpClient::stdio(std::move(mcpOptions));
                }
                else if (server.transport == "http") {
                    if (server.url.empty()) {
                        spdlog::warn("[mcp] Server '{}' has no url",
                                     server.name);
                        continue;
                    }
                    agent_sdk::mcp::StreamableHttpMcpOptions mcpOptions;
                    mcpOptions.endpoint_url = server.url;
                    mcpOptions.headers = server.headers;
                    client = agent_sdk::mcp::McpClient::streamable_http(
                        std::move(mcpOptions));
                }
                else if (server.transport == "sse") {
                    if (server.url.empty()) {
                        spdlog::warn("[mcp] Server '{}' has no url",
                                     server.name);
                        continue;
                    }
                    agent_sdk::mcp::LegacySseMcpOptions mcpOptions;
                    mcpOptions.sse_url = server.url;
                    mcpOptions.headers = server.headers;
                    client = agent_sdk::mcp::McpClient::legacy_sse(
                        std::move(mcpOptions));
                }
                else {
                    spdlog::warn("[mcp] Server '{}' has unknown transport '{}'",
                                 server.name, server.transport);
                    continue;
                }
                const auto mounted = client->as_tools();
                spdlog::info("[mcp] Server '{}' mounted {} tool(s)",
                             server.name, mounted.size());
                for (const auto &tool : mounted) {
                    addTool(tool);
                }
                mcpClients.push_back(std::move(client));
            }
            catch (const std::exception &error) {
                spdlog::warn("[mcp] Failed to load server '{}': {}",
                             server.name, error.what());
            }
        }
        auto callUsage = std::make_shared<ChatUsage>();
        agent_sdk::Agent agent(
            useGemini ? agent_sdk::LlmProvider::GEMINI
                      : agent_sdk::LlmProvider::OPENAI_COMPATIBLE,
            config.model, systemPrompt, std::move(tools), options,
            config.apiKey,
            std::make_unique<AgentTransport>(http, useGemini, callUsage));
        agent.setHistory("request", history);
        const auto &lastMessage = messages.back();
        std::vector<agent_sdk::ContentPart> lastParts;
        if (!lastMessage.imagesBase64.empty()) {
            lastParts.push_back(
                agent_sdk::ContentPart::make_text(lastMessage.content));
            for (const auto &image : lastMessage.imagesBase64) {
                lastParts.push_back(
                    agent_sdk::ContentPart::image_base64(image, "image/png"));
            }
        }
        agent_sdk::AgentResult result;
        if (onProgress) {
            auto progressCallback = [&onProgress](
                                        const agent_sdk::StreamChunk &chunk) {
                if (chunk.type == agent_sdk::StreamChunk::TOOL_CALL) {
                    const auto toolName =
                        chunk.data.value("tool_name", std::string{});
                    const auto args =
                        chunk.data.value("arguments", nlohmann::json::object());
                    onProgress(ChatProgressEvent{
                        ChatProgressEvent::Kind::ToolCall, toolName,
                        summarizeToolArgs(toolName, args), true});
                }
                else if (chunk.type == agent_sdk::StreamChunk::TOOL_RESULT) {
                    const auto toolName =
                        chunk.data.value("tool_name", std::string{});
                    const auto toolRes =
                        chunk.data.value("result", nlohmann::json::object());
                    const bool ok =
                        toolRes.is_object() ? toolRes.value("ok", true) : true;
                    onProgress(ChatProgressEvent{
                        ChatProgressEvent::Kind::ToolResult, toolName,
                        summarizeToolResult(toolName, toolRes), ok});
                }
            };
            if (!lastParts.empty()) {
                result = agent.runStream("request", lastParts,
                                         std::move(progressCallback));
            }
            else {
                result = agent.runStream("request", lastMessage.content,
                                         std::move(progressCallback));
            }
        }
        else {
            if (!lastParts.empty()) {
                result = agent.run("request", lastParts);
            }
            else {
                result = agent.run("request", lastMessage.content);
            }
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
        return ChatResult{std::move(text), configUpdated, *callUsage};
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

PolishHistory::PolishHistory(std::size_t maxRounds) : m_maxRounds(maxRounds)
{
}

void PolishHistory::setMaxRounds(std::size_t maxRounds)
{
    std::lock_guard lock(m_mutex);
    m_maxRounds = maxRounds;
    while (m_turns.size() > m_maxRounds) {
        m_turns.pop_front();
    }
}

std::size_t PolishHistory::maxRounds() const
{
    std::lock_guard lock(m_mutex);
    return m_maxRounds;
}

std::vector<PolishTurn> PolishHistory::turns() const
{
    std::lock_guard lock(m_mutex);
    return {m_turns.begin(), m_turns.end()};
}

void PolishHistory::record(std::string input, std::string output)
{
    if (input.empty() || output.empty()) {
        return;
    }
    std::lock_guard lock(m_mutex);
    m_turns.push_back({std::move(input), std::move(output)});
    while (m_turns.size() > m_maxRounds) {
        m_turns.pop_front();
    }
}

void PolishHistory::clear()
{
    std::lock_guard lock(m_mutex);
    m_turns.clear();
}

std::expected<LlmOutput, std::string>
polishText(HttpClient &http, const LlmConfig &config, const std::string &text,
           const std::string &context, const std::string &hotwords,
           const std::vector<PolishTurn> &history)
{
    if (text.empty()) {
        return std::unexpected("text is empty");
    }
    if (config.endpoint.empty() || config.model.empty()) {
        return std::unexpected("LLM endpoint or model is not configured");
    }
    const auto trimmedContext = trimContext(context);
    spdlog::info("[llm] context {} -> {} bytes, {} history rounds",
                 context.size(), trimmedContext.size(), history.size());
    auto prompt = [&](std::string value) {
        replaceAll(value, "{{input}}", text);
        replaceAll(value, "{{context}}", trimmedContext);
        replaceAll(value, "{{hotwords}}", hotwords);
        return value;
    };
    try {
        nlohmann::json messages = nlohmann::json::array();
        messages.push_back(
            {{"role", "system"}, {"content", prompt(config.systemPrompt)}});
        for (const auto &turn : history) {
            if (turn.input.empty() || turn.output.empty()) {
                continue;
            }
            messages.push_back({{"role", "user"}, {"content", turn.input}});
            messages.push_back(
                {{"role", "assistant"}, {"content", turn.output}});
        }
        messages.push_back(
            {{"role", "user"}, {"content", prompt(config.userPrompt)}});
        nlohmann::json payload = {{"model", config.model},
                                  {"stream", false},
                                  {"temperature", 0.1},
                                  {"reasoning_effort", "low"},
                                  {"messages", std::move(messages)}};
        if (config.managedLocalService) {
            payload["chat_template_kwargs"] = {{"enable_thinking", false}};
        }
        HttpRequest request;
        request.url = config.endpoint;
        request.body = payload.dump();
        request.timeout = std::chrono::seconds(60);
        request.headers["Content-Type"] = "application/json";
        for (const auto &[name, value] : providerHeaders(config.endpoint)) {
            request.headers[name] = value;
        }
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

LlmConfig loadLlmConfigFromDocument(const nlohmann::json &document)
{
    LlmConfig config;
    if (!document.is_object()) {
        return config;
    }
    const auto settings = document.value("settings", nlohmann::json::object());
    const auto providerId = settings.value("llmProviderId", std::string{});
    const auto presets = document.value("llmPresets", nlohmann::json::object());
    if (!providerId.empty() && presets.contains(providerId) &&
        presets.at(providerId).is_object())
    {
        const auto &provider = presets.at(providerId);
        config.endpoint = provider.value("endpoint", std::string{});
        config.model = provider.value("currentModel", std::string{});
        config.apiKey = provider.value("apiKey", std::string{});
        config.apiFormat = provider.value("apiFormat", std::string{});
        if (config.apiFormat.empty()) {
            config.apiFormat =
                config.endpoint.find("generativelanguage.googleapis.com") !=
                        std::string::npos
                    ? "gemini"
                    : "openai";
        }
        config.managedLocalService =
            provider.value("managedLocalService", false);
    }
    return config;
}

LlmConfig loadLlmConfig(const ConfigStore &store)
{
    return loadLlmConfigFromDocument(store.document());
}

std::expected<std::vector<std::string>, std::string>
correctSubtitles(HttpClient &http, const LlmConfig &config,
                 const std::vector<std::string> &texts,
                 const std::function<bool()> &isCancelled,
                 const std::function<void(int, int)> &onProgress)
{
    if (texts.empty()) {
        return std::vector<std::string>{};
    }
    if (config.endpoint.empty() || config.model.empty()) {
        return std::unexpected("LLM endpoint or model is not configured");
    }
    constexpr std::size_t kBatchSize = 30;
    constexpr std::size_t kMaxBatchChars = 2400;
    std::vector<std::string> result = texts;
    const int totalBatches =
        static_cast<int>((texts.size() + kBatchSize - 1) / kBatchSize);
    int doneBatches = 0;
    std::size_t index = 0;
    while (index < texts.size()) {
        if (isCancelled && isCancelled()) {
            return std::unexpected("cancelled");
        }
        std::size_t end = index;
        std::size_t chars = 0;
        while (end < texts.size() && end - index < kBatchSize) {
            const std::size_t nextChars = texts[end].size();
            if (end > index && chars + nextChars > kMaxBatchChars) {
                break;
            }
            chars += nextChars;
            ++end;
        }
        nlohmann::json input = nlohmann::json::array();
        for (std::size_t i = index; i < end; ++i) {
            input.push_back(texts[i]);
        }
        try {
            const std::string systemPrompt =
                "You are a careful subtitle proofreader. Correct speech "
                "recognition errors, homophones, typos and internal "
                "punctuation in each subtitle entry. Remove any trailing "
                "punctuation mark at the end of every subtitle entry (such as "
                "periods, commas, exclamation marks, question marks, colons, "
                "semicolons or ellipses), and never add punctuation at the "
                "end of an entry. Do not translate, summarize, merge, split "
                "or otherwise change the number or order of entries. Return "
                "ONLY a JSON array of strings with exactly the same number of "
                "elements in the same order, each element being the corrected "
                "text of the corresponding input entry.";
            nlohmann::json payload = {
                {"model", config.model},
                {"stream", false},
                {"temperature", 0.1},
                {"messages",
                 nlohmann::json::array(
                     {{{"role", "system"}, {"content", systemPrompt}},
                      {{"role", "user"}, {"content", input.dump()}}})}};
            if (config.managedLocalService) {
                payload["chat_template_kwargs"] = {{"enable_thinking", false}};
            }
            HttpRequest request;
            request.url = config.endpoint;
            request.body = payload.dump();
            request.timeout = std::chrono::seconds(120);
            request.headers["Content-Type"] = "application/json";
            for (const auto &[name, value] : providerHeaders(config.endpoint)) {
                request.headers[name] = value;
            }
            if (!config.apiKey.empty()) {
                request.headers["Authorization"] = "Bearer " + config.apiKey;
            }
            const auto response = http.post(request);
            logLlmExchangeAndAccumulate("subtitle", request.body,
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
            std::string content = document.at("choices")
                                      .at(0)
                                      .at("message")
                                      .at("content")
                                      .get<std::string>();
            const auto think = content.find("</think>");
            if (think != std::string::npos) {
                content.erase(0, think + 8);
            }
            trimWhitespace(content);
            const auto firstBracket = content.find('[');
            const auto lastBracket = content.rfind(']');
            if (firstBracket == std::string::npos ||
                lastBracket == std::string::npos || lastBracket < firstBracket)
            {
                return std::unexpected(
                    "LLM response did not contain a JSON array");
            }
            const auto parsed = nlohmann::json::parse(
                content.substr(firstBracket, lastBracket - firstBracket + 1));
            if (!parsed.is_array() || parsed.size() != end - index) {
                return std::unexpected(
                    "LLM response entry count does not match subtitles");
            }
            for (std::size_t i = 0; i < parsed.size(); ++i) {
                if (!parsed[i].is_string()) {
                    return std::unexpected(
                        "LLM response contains a non-string subtitle entry");
                }
                auto corrected = parsed[i].get<std::string>();
                trimWhitespace(corrected);
                corrected = normalizeSubtitleText(std::move(corrected));
                if (!corrected.empty()) {
                    result[index + i] = std::move(corrected);
                }
            }
        }
        catch (const std::exception &error) {
            return std::unexpected(std::string("LLM response error: ") +
                                   error.what());
        }
        index = end;
        ++doneBatches;
        if (onProgress) {
            onProgress(doneBatches, totalBatches);
        }
    }
    return result;
}

namespace
{
std::string truncateUtf8Bytes(const std::string &text, std::size_t maxBytes)
{
    if (text.size() <= maxBytes) {
        return text;
    }
    std::size_t pos = maxBytes;
    while (pos > 0 && (static_cast<unsigned char>(text[pos]) & 0xC0) == 0x80) {
        --pos;
    }
    return text.substr(0, pos);
}

std::string truncateUtf8Codepoints(const std::string &text,
                                   std::size_t maxCodepoints)
{
    std::size_t count = 0;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto byte = static_cast<unsigned char>(text[pos]);
        std::size_t len = 1;
        if ((byte & 0xE0) == 0xC0) {
            len = 2;
        }
        else if ((byte & 0xF0) == 0xE0) {
            len = 3;
        }
        else if ((byte & 0xF8) == 0xF0) {
            len = 4;
        }
        if (pos + len > text.size()) {
            break;
        }
        if (count >= maxCodepoints) {
            return text.substr(0, pos) + "…";
        }
        pos += len;
        ++count;
    }
    return text;
}

std::string cleanGeneratedTitle(std::string result)
{
    if (const auto think = result.find("</think>"); think != std::string::npos)
    {
        result.erase(0, think + 8);
    }
    trimWhitespace(result);
    std::string firstLine;
    for (const char ch : result) {
        if (ch == '\r' || ch == '\n') {
            if (!firstLine.empty()) {
                break;
            }
            continue;
        }
        firstLine.push_back(ch);
    }
    result = std::move(firstLine);
    trimWhitespace(result);

    while (!result.empty() && (result.front() == '#' || result.front() == '*'))
    {
        result.erase(result.begin());
        trimWhitespace(result);
    }

    static constexpr std::string_view kPrefixes[] = {
        "标题：", "标题:", "Title:", "title:"};
    for (const auto prefix : kPrefixes) {
        if (result.starts_with(prefix)) {
            result.erase(0, prefix.size());
            trimWhitespace(result);
            break;
        }
    }

    static constexpr std::pair<std::string_view, std::string_view>
        kQuotePairs[] = {
            {"\"", "\""}, {"'", "'"},   {"“", "”"},
            {"「", "」"}, {"《", "》"}, {"**", "**"},
    };
    bool stripped = true;
    while (stripped && !result.empty()) {
        stripped = false;
        for (const auto &[open, close] : kQuotePairs) {
            if (result.size() > open.size() + close.size() &&
                result.starts_with(open) && result.ends_with(close))
            {
                result = result.substr(
                    open.size(), result.size() - open.size() - close.size());
                trimWhitespace(result);
                stripped = true;
            }
        }
    }

    static constexpr std::string_view kTrailingPunct[] = {
        ".", "。", "!", "！", "?", "？", ";", "；", ",", "，", ":", "："};
    bool trimmedPunct = true;
    while (trimmedPunct && !result.empty()) {
        trimmedPunct = false;
        for (const auto punct : kTrailingPunct) {
            if (result.ends_with(punct)) {
                result.erase(result.size() - punct.size());
                trimWhitespace(result);
                trimmedPunct = true;
            }
        }
    }

    return truncateUtf8Codepoints(result, 24);
}
} // namespace

std::expected<std::string, std::string>
generateChatTitle(HttpClient &http, const LlmConfig &config,
                  const std::string &userMessage,
                  const std::string &assistantReply)
{
    std::string trimmedUser = userMessage;
    trimWhitespace(trimmedUser);
    if (trimmedUser.empty()) {
        return std::unexpected("user message is empty");
    }
    if (config.endpoint.empty() || config.model.empty()) {
        return std::unexpected("LLM endpoint or model is not configured");
    }
    std::string userContent = "User: " + truncateUtf8Bytes(trimmedUser, 600);
    std::string trimmedReply = assistantReply;
    trimWhitespace(trimmedReply);
    if (!trimmedReply.empty()) {
        userContent += "\nAssistant: " + truncateUtf8Bytes(trimmedReply, 600);
    }
    try {
        const std::string systemPrompt =
            "Generate a short, concise title for the conversation below. "
            "Use the same language as the user's message. Keep it under 12 "
            "Chinese characters or 6 English words. Output only the title "
            "itself, with no quotes, markdown, prefix, or trailing "
            "punctuation.";
        nlohmann::json payload = {
            {"model", config.model},
            {"stream", false},
            {"temperature", 0.3},
            {"reasoning_effort", "low"},
            {"messages", nlohmann::json::array(
                             {{{"role", "system"}, {"content", systemPrompt}},
                              {{"role", "user"}, {"content", userContent}}})}};
        if (config.managedLocalService) {
            payload["chat_template_kwargs"] = {{"enable_thinking", false}};
        }
        HttpRequest request;
        request.url = config.endpoint;
        request.body = payload.dump();
        request.timeout = std::chrono::seconds(30);
        request.headers["Content-Type"] = "application/json";
        for (const auto &[name, value] : providerHeaders(config.endpoint)) {
            request.headers[name] = value;
        }
        if (!config.apiKey.empty()) {
            request.headers["Authorization"] = "Bearer " + config.apiKey;
        }
        const auto response = http.post(request);
        logLlmExchangeAndAccumulate("title", request.body,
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
        auto content = document.at("choices")
                           .at(0)
                           .at("message")
                           .at("content")
                           .get<std::string>();
        auto title = cleanGeneratedTitle(std::move(content));
        if (title.empty()) {
            return std::unexpected("generated title is empty");
        }
        return title;
    }
    catch (const std::exception &error) {
        return std::unexpected(std::string("LLM response error: ") +
                               error.what());
    }
}
} // namespace zenny::core
