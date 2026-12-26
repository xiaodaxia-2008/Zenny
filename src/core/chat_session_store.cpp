#include "chat_session_store.h"

#include "file_replace.h"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <atomic>
#include <chrono>
#include <format>
#include <fstream>

namespace zenny::core
{
namespace
{
constexpr int kSchemaVersion = 1;
std::atomic<std::uint64_t> g_sessionCounter{0};

nlohmann::json serializeMessage(const ChatStoredMessage &message)
{
    nlohmann::json json = {
        {"role", message.role},           {"content", message.content},
        {"isError", message.isError},     {"outline", message.outline},
        {"toolCount", message.toolCount},
    };
    if (!message.modelPrefix.empty()) {
        json["modelPrefix"] = message.modelPrefix;
    }
    return json;
}

ChatStoredMessage parseMessage(const nlohmann::json &json)
{
    ChatStoredMessage message;
    if (!json.is_object()) {
        return message;
    }
    message.role = json.value("role", std::string{});
    message.content = json.value("content", std::string{});
    message.isError = json.value("isError", false);
    message.outline = json.value("outline", std::string{});
    message.toolCount = json.value("toolCount", 0);
    message.modelPrefix = json.value("modelPrefix", std::string{});
    return message;
}
} // namespace

std::int64_t currentUnixSeconds()
{
    const auto now = std::chrono::system_clock::now();
    return std::chrono::duration_cast<std::chrono::seconds>(
               now.time_since_epoch())
        .count();
}

std::string generateChatSessionId()
{
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
    const auto seq = g_sessionCounter.fetch_add(1, std::memory_order_relaxed);
    return std::format("{:x}-{:x}", static_cast<std::uint64_t>(ms), seq);
}

ChatSessionsSnapshot loadChatSessions(const std::filesystem::path &path)
{
    ChatSessionsSnapshot snapshot;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        return snapshot;
    }
    try {
        std::ifstream in(path, std::ios::binary);
        if (!in.is_open()) {
            return snapshot;
        }
        const auto doc = nlohmann::json::parse(in);
        if (!doc.is_object()) {
            return snapshot;
        }
        if (const auto it = doc.find("sessions");
            it != doc.end() && it->is_array())
        {
            for (const auto &item : *it) {
                if (!item.is_object()) {
                    continue;
                }
                ChatSessionRecord record;
                record.id = item.value("id", std::string{});
                if (record.id.empty()) {
                    continue;
                }
                record.title = item.value("title", std::string{});
                record.createdAt = item.value("createdAt", std::int64_t{0});
                record.updatedAt = item.value("updatedAt", std::int64_t{0});
                record.inputTokens =
                    item.value("inputTokens", std::uint64_t{0});
                record.outputTokens =
                    item.value("outputTokens", std::uint64_t{0});
                record.cachedTokens =
                    item.value("cachedTokens", std::uint64_t{0});
                if (const auto mit = item.find("messages");
                    mit != item.end() && mit->is_array())
                {
                    for (const auto &msgJson : *mit) {
                        auto msg = parseMessage(msgJson);
                        if (!msg.role.empty()) {
                            record.messages.push_back(std::move(msg));
                        }
                    }
                }
                if (!record.messages.empty()) {
                    snapshot.sessions.push_back(std::move(record));
                }
            }
        }
        if (const auto it = doc.find("openSessionIds");
            it != doc.end() && it->is_array())
        {
            for (const auto &idJson : *it) {
                if (idJson.is_string()) {
                    snapshot.openSessionIds.push_back(
                        idJson.get<std::string>());
                }
            }
        }
        snapshot.activeSessionId = doc.value("activeSessionId", std::string{});
    }
    catch (const std::exception &ex) {
        spdlog::warn("[chat] Failed to load chat sessions from '{}': {}",
                     path.string(), ex.what());
    }
    return snapshot;
}

bool saveChatSessions(const std::filesystem::path &path,
                      const ChatSessionsSnapshot &snapshot, std::string &error)
{
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    nlohmann::json sessionsJson = nlohmann::json::array();
    for (const auto &record : snapshot.sessions) {
        if (record.id.empty() || record.messages.empty()) {
            continue;
        }
        nlohmann::json messagesJson = nlohmann::json::array();
        for (const auto &msg : record.messages) {
            messagesJson.push_back(serializeMessage(msg));
        }
        sessionsJson.push_back({
            {"id", record.id},
            {"title", record.title},
            {"createdAt", record.createdAt},
            {"updatedAt", record.updatedAt},
            {"inputTokens", record.inputTokens},
            {"outputTokens", record.outputTokens},
            {"cachedTokens", record.cachedTokens},
            {"messages", std::move(messagesJson)},
        });
    }
    const nlohmann::json doc = {
        {"version", kSchemaVersion},
        {"sessions", std::move(sessionsJson)},
        {"openSessionIds", snapshot.openSessionIds},
        {"activeSessionId", snapshot.activeSessionId},
    };
    auto tmp = path;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            error = "failed to open temporary chat history file";
            return false;
        }
        const std::string encoded = doc.dump(2);
        out.write(encoded.data(), static_cast<std::streamsize>(encoded.size()));
        out.flush();
        if (!out) {
            error = "failed to write temporary chat history file";
            return false;
        }
    }
    if (!replaceFile(tmp, path, error)) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}
} // namespace zenny::core
