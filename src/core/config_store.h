#pragma once

#include <expected>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <mutex>
#include <optional>
#include <string>

namespace zenny::core
{
struct LlmProviderUpdate
{
    std::string endpoint;
    std::string model;
    std::optional<std::string> apiKey;
    std::optional<std::string> apiFormat;
};

struct AsrProviderUpdate
{
    std::string endpoint;
    std::string model;
    std::optional<std::string> apiKey;
};

class ConfigStore final
{
public:
    ConfigStore(std::filesystem::path defaultsPath,
                std::filesystem::path userPath);
    ConfigStore(nlohmann::json defaults, std::filesystem::path userPath);
    bool load(std::string &error);
    bool save(std::string &error);
    nlohmann::json document() const;
    nlohmann::json defaults() const;
    bool replaceDocument(nlohmann::json document, std::string &error);
    std::expected<nlohmann::json, std::string>
    mergeDocument(const nlohmann::json &baseline,
                  const nlohmann::json &document);
    nlohmann::json state() const;
    std::string triggerHotkey() const;
    bool applyPatch(const nlohmann::json &patch, std::string &error);
    std::expected<void, std::string>
    updateLlmProvider(const LlmProviderUpdate &update);
    std::expected<void, std::string>
    updateAsrProvider(const AsrProviderUpdate &update);
    bool reset(std::string &error);

private:
    bool saveLocked(const nlohmann::json &config, std::string &error);
    mutable std::mutex m_mutex;
    std::filesystem::path m_defaultsPath;
    std::filesystem::path m_userPath;
    bool m_defaultsFromMemory = false;
    nlohmann::json m_defaults = nlohmann::json::object();
    nlohmann::json m_config = nlohmann::json::object();
};
} // namespace zenny::core
