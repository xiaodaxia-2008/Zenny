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

ConfigStore::ConfigStore(nlohmann::json defaults,
                         std::filesystem::path userPath)
    : m_userPath(std::move(userPath)), m_defaults(std::move(defaults)),
      m_defaultsFromMemory(true)
{
}

bool ConfigStore::load(std::string &error)
{
    std::lock_guard lock(m_mutex);
    try {
        if (!m_defaultsFromMemory) {
            std::ifstream defaults(m_defaultsPath);
            if (!defaults) {
                error = "cannot open defaults file: " + m_defaultsPath.string();
                return false;
            }
            defaults >> m_defaults;
        }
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

nlohmann::json ConfigStore::document() const
{
    std::lock_guard lock(m_mutex);
    return m_config;
}

bool ConfigStore::replaceDocument(nlohmann::json document, std::string &error)
{
    if (!document.is_object()) {
        error = "configuration document must be an object";
        return false;
    }
    std::lock_guard lock(m_mutex);
    if (!saveLocked(document, error)) {
        return false;
    }
    m_config = std::move(document);
    return true;
}

bool ConfigStore::replaceDocumentIfUnchanged(const nlohmann::json &expected,
                                             nlohmann::json document,
                                             std::string &error)
{
    if (!document.is_object()) {
        error = "configuration document must be an object";
        return false;
    }
    std::lock_guard lock(m_mutex);
    if (m_config != expected) {
        error = "configuration changed since it was loaded";
        return false;
    }
    if (!saveLocked(document, error)) {
        return false;
    }
    m_config = std::move(document);
    return true;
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

std::string ConfigStore::triggerHotkey() const
{
    std::lock_guard lock(m_mutex);
    const auto settings = m_config.find("settings");
    if (settings == m_config.end() || !settings->is_object()) {
        return {};
    }
    return settings->value("triggerHotkey", std::string{});
}

nlohmann::json ConfigStore::state() const
{
    std::lock_guard lock(m_mutex);
    const auto settings = m_config.value("settings", nlohmann::json::object());
    nlohmann::json result = nlohmann::json::object();
    for (const auto *key : {"theme",
                            "language",
                            "activeMode",
                            "triggerHotkey",
                            "modeSwitchHotkey",
                            "revisionHotkey",
                            "useClipboard",
                            "copyToClipboard",
                            "restoreClipboard",
                            "startMinimized",
                            "pasteDelayMs",
                            "overlayOpacity",
                            "asrProviderId",
                            "hotwords",
                            "ttsProvider",
                            "ttsEdgeVoice",
                            "ocrEnglishWordsOnly",
                            "llmProviderId",
                            "llmSystemPrompt",
                            "llmUserPrompt"})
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
    if (!validation) {
        error = validation.error();
        return false;
    }
    std::lock_guard lock(m_mutex);
    if (patch.contains("asrProviderId") &&
        (!m_config.contains("asrPresets") ||
         !m_config.at("asrPresets")
              .contains(patch.at("asrProviderId").get<std::string>())))
    {
        error = "unknown ASR provider";
        return false;
    }
    if (patch.contains("llmProviderId") &&
        (!m_config.contains("llmPresets") ||
         !m_config.at("llmPresets")
              .contains(patch.at("llmProviderId").get<std::string>())))
    {
        error = "unknown LLM provider";
        return false;
    }
    auto next = m_config;
    for (const auto &[key, value] : patch.items()) {
        next["settings"][key] = value;
    }
    if (!saveLocked(next, error)) {
        return false;
    }
    m_config = std::move(next);
    return true;
}

bool ConfigStore::reset(std::string &error)
{
    std::lock_guard lock(m_mutex);
    if (!saveLocked(m_defaults, error)) {
        return false;
    }
    m_config = m_defaults;
    return true;
}
} // namespace zenny::core
