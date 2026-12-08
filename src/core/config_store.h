#pragma once

#include <nlohmann/json.hpp>

#include <filesystem>
#include <mutex>
#include <string>

namespace zenny::core
{
class ConfigStore final
{
public:
    ConfigStore(std::filesystem::path defaultsPath,
                std::filesystem::path userPath);
    bool load(std::string &error);
    bool save(std::string &error);
    nlohmann::json state() const;
    bool applyPatch(const nlohmann::json &patch, std::string &error);
    bool reset(std::string &error);

private:
    bool saveLocked(const nlohmann::json &config, std::string &error);
    mutable std::mutex m_mutex;
    std::filesystem::path m_defaultsPath;
    std::filesystem::path m_userPath;
    nlohmann::json m_defaults = nlohmann::json::object();
    nlohmann::json m_config = nlohmann::json::object();
};
} // namespace zenny::core
