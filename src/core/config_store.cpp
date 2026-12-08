#include "config_store.h"
#include "config_api.h"
#include "file_replace.h"

#include <fstream>

namespace zenny::core
{
ConfigStore::ConfigStore(std::filesystem::path defaultsPath,
                         std::filesystem::path userPath)
    : m_defaultsPath(std::move(defaultsPath)), m_userPath(std::move(userPath))
{
}

bool ConfigStore::load(std::string &error)
{
    std::lock_guard lock(m_mutex);
    try {
        std::ifstream defaults(m_defaultsPath);
        if (!defaults) {
            error = "cannot open defaults file: " + m_defaultsPath.string();
            return false;
        }
        defaults >> m_defaults;
        m_config = m_defaults;
        std::ifstream user(m_userPath);
        if (user) {
            nlohmann::json value;
            user >> value;
            m_config.merge_patch(value);
        }
        return true;
    }
    catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}

bool ConfigStore::save(std::string &error)
{
    std::lock_guard lock(m_mutex);
    return saveLocked(m_config, error);
}

bool ConfigStore::saveLocked(const nlohmann::json &config, std::string &error)
{
    try {
        if (!m_userPath.parent_path().empty()) {
            std::filesystem::create_directories(m_userPath.parent_path());
        }
        const auto temporary = m_userPath.string() + ".tmp";
        {
            std::ofstream output(temporary, std::ios::trunc);
            if (!output) {
                error = "cannot write temporary config file";
                return false;
            }
            output << config.dump(2);
            output.close();
            if (!output) {
                error = "failed to write temporary config file";
                return false;
            }
        }
        if (!replaceFile(temporary, m_userPath, error)) {
            return false;
        }
        return true;
    }
    catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}

nlohmann::json ConfigStore::state() const
{
    std::lock_guard lock(m_mutex);
    const auto settings = m_config.value("settings", nlohmann::json::object());
    nlohmann::json result = nlohmann::json::object();
    for (const auto *key :
         {"theme", "language", "activeMode", "triggerHotkey",
          "modeSwitchHotkey", "revisionHotkey", "useClipboard",
          "copyToClipboard", "restoreClipboard", "startMinimized",
          "pasteDelayMs", "overlayOpacity"})
    {
        if (settings.contains(key)) {
            result[key] = settings.at(key);
        }
    }
    return result;
}

bool ConfigStore::applyPatch(const nlohmann::json &patch, std::string &error)
{
    const auto validation = validateConfigPatch(patch);
    if (!validation.success) {
        error = validation.error;
        return false;
    }
    std::lock_guard lock(m_mutex);
    auto next = m_config;
    for (const auto &[key, value] : patch.items()) {
        next["settings"][key] = value;
    }
    if (!saveLocked(next, error)) return false;
    m_config = std::move(next);
    return true;
}

bool ConfigStore::reset(std::string &error)
{
    std::lock_guard lock(m_mutex);
    if (!saveLocked(m_defaults, error)) return false;
    m_config = m_defaults;
    return true;
}
} // namespace zenny::core
