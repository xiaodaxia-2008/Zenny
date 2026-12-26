#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace zenny::core
{
struct ChatStoredMessage
{
    std::string role;
    std::string content;
    bool isError = false;
    std::string outline;
    int toolCount = 0;
    std::string modelPrefix;
};

struct ChatSessionRecord
{
    std::string id;
    std::string title;
    std::int64_t createdAt = 0;
    std::int64_t updatedAt = 0;
    std::uint64_t inputTokens = 0;
    std::uint64_t outputTokens = 0;
    std::uint64_t cachedTokens = 0;
    std::vector<ChatStoredMessage> messages;
};

struct ChatSessionsSnapshot
{
    std::vector<ChatSessionRecord> sessions;
    std::vector<std::string> openSessionIds;
    std::string activeSessionId;
};

std::string generateChatSessionId();
std::int64_t currentUnixSeconds();

ChatSessionsSnapshot loadChatSessions(const std::filesystem::path &path);
bool saveChatSessions(const std::filesystem::path &path,
                      const ChatSessionsSnapshot &snapshot, std::string &error);
} // namespace zenny::core
