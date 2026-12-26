#include "config_store.h"
#include "config_api.h"
#include "file_replace.h"

#include <fstream>
#include <optional>
#include <set>
#include <utility>

namespace zenny::core
{
namespace
{
using OptionalJson = std::optional<nlohmann::json>;

std::expected<OptionalJson, std::string> mergeValue(const OptionalJson &base,
                                                    const OptionalJson &local,
                                                    const OptionalJson &remote,
                                                    const std::string &path)
{
    if (local == base) {
        return remote;
    }
    if (remote == base || local == remote) {
        return local;
    }
    if (base && local && remote && base->is_object() && local->is_object() &&
        remote->is_object())
    {
        std::set<std::string> keys;
        for (const auto *object : {&*base, &*local, &*remote}) {
            for (auto it = object->begin(); it != object->end(); ++it) {
                keys.insert(it.key());
            }
        }
        nlohmann::json result = nlohmann::json::object();
        const auto find = [](const nlohmann::json &object,
                             const std::string &key) -> OptionalJson {
            const auto it = object.find(key);
            return it == object.end() ? std::nullopt : OptionalJson(*it);
        };
        for (const auto &key : keys) {
            auto value = mergeValue(find(*base, key), find(*local, key),
                                    find(*remote, key), path + "/" + key);
            if (!value) {
                return std::unexpected(value.error());
            }
            if (*value) {
                result[key] = std::move(**value);
            }
        }
        return OptionalJson(std::move(result));
    }
    return std::unexpected("configuration conflict at " + path);
}

// Endpoints that moved: the old addresses still answer, the new ones are the
// ones to use (https://opencode.ai/docs/console/harnesses/).
constexpr std::pair<const char *, const char *> kMovedEndpoints[] = {
    {"https://opencode.ai/zen/go/v1/chat/completions",
     "https://opencode.ai/inference/go/openai/v1/chat/completions"},
    {"https://opencode.ai/zen/v1/chat/completions",
     "https://opencode.ai/inference/openai/v1/chat/completions"},
};

// Saved settings keep the address they were written with: follow the move.
void migrateMovedEndpoints(nlohmann::json &config)
{
    const auto providers = config.find("llmPresets");
    if (providers == config.end() || !providers->is_object()) {
        return;
    }
    for (auto &provider : providers->items()) {
        if (!provider.value().is_object()) {
            continue;
        }
        const auto endpoint = provider.value().find("endpoint");
        if (endpoint == provider.value().end() || !endpoint->is_string()) {
            continue;
        }
        for (const auto &[from, to] : kMovedEndpoints) {
            if (endpoint->get<std::string>() == from) {
                *endpoint = to;
            }
        }
    }
}
} // namespace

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
        migrateMovedEndpoints(m_config);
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

nlohmann::json ConfigStore::defaults() const
{
    std::lock_guard lock(m_mutex);
    return m_defaults;
}

std::expected<void, std::string>
ConfigStore::updateLlmProvider(const LlmProviderUpdate &update)
{
    if ((!update.endpoint.starts_with("https://") &&
         !update.endpoint.starts_with("http://")) ||
        update.endpoint.size() > 2048 ||
        update.endpoint.find_first_of(" \t\r\n") != std::string::npos ||
        update.model.empty() || update.model.size() > 256 ||
        (update.apiKey &&
         (update.apiKey->size() > 4096 ||
          update.apiKey->find_first_of("\r\n") != std::string::npos)))
    {
        return std::unexpected("invalid LLM provider settings");
    }
    std::lock_guard lock(m_mutex);
    try {
        auto document = m_config;
        const auto id =
            document.at("settings").at("llmProviderId").get<std::string>();
        auto &provider = document.at("llmPresets").at(id);
        provider["endpoint"] = update.endpoint;
        provider["currentModel"] = update.model;
        if (update.apiKey) {
            provider["apiKey"] = *update.apiKey;
        }
        if (update.apiFormat) {
            if (*update.apiFormat != "openai" && *update.apiFormat != "gemini")
            {
                return std::unexpected("invalid LLM API format");
            }
            provider["apiFormat"] = *update.apiFormat;
        }
        std::string error;
        if (!saveLocked(document, error)) {
            return std::unexpected(error);
        }
        m_config = std::move(document);
        return {};
    }
    catch (const std::exception &error) {
        return std::unexpected(error.what());
    }
}

std::expected<void, std::string>
ConfigStore::updateAsrProvider(const AsrProviderUpdate &update)
{
    if ((!update.endpoint.starts_with("https://") &&
         !update.endpoint.starts_with("http://")) ||
        update.endpoint.size() > 2048 ||
        update.endpoint.find_first_of(" \t\r\n") != std::string::npos ||
        update.model.empty() || update.model.size() > 256 ||
        (update.apiKey &&
         (update.apiKey->size() > 4096 ||
          update.apiKey->find_first_of("\r\n") != std::string::npos)))
    {
        return std::unexpected("invalid ASR provider settings");
    }
    std::lock_guard lock(m_mutex);
    try {
        auto document = m_config;
        const auto id =
            document.at("settings").at("asrProviderId").get<std::string>();
        auto &provider = document.at("asrPresets").at(id);
        if (!provider.value("online", false)) {
            return std::unexpected("selected ASR provider is not online");
        }
        provider["endpoint"] = update.endpoint;
        provider["currentModel"] = update.model;
        if (update.apiKey) {
            provider["apiKey"] = *update.apiKey;
        }
        std::string error;
        if (!saveLocked(document, error)) {
            return std::unexpected(error);
        }
        m_config = std::move(document);
        return {};
    }
    catch (const std::exception &error) {
        return std::unexpected(error.what());
    }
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

std::expected<nlohmann::json, std::string>
ConfigStore::mergeDocument(const nlohmann::json &baseline,
                           const nlohmann::json &document)
{
    if (!baseline.is_object() || !document.is_object()) {
        return std::unexpected("configuration document must be an object");
    }
    std::lock_guard lock(m_mutex);
    auto merged = mergeValue(OptionalJson{baseline}, OptionalJson{document},
                             OptionalJson{m_config}, "");
    if (!merged) {
        return std::unexpected(merged.error());
    }
    std::string error;
    if (!saveLocked(**merged, error)) {
        return std::unexpected(error);
    }
    m_config = std::move(**merged);
    return m_config;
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
                            "revisionHotkey",
                            "screenshotHotkey",
                            "screenshotFormat",
                            "recordingQuality",
                            "recordingCodec",
                            "recordingAudioSource",
                            "recordingMouseHighlight",
                            "recordingKeyboardDisplay",
                            "voiceControlKeywordsEnabled",
                            "voiceStopAsrKeyword",
                            "voiceStopLlmKeyword",
                            "voiceStopOcrLlmKeyword",
                            "voiceSendKeyword",
                            "wakeWordEnabled",
                            "wakeWordLanguage",
                            "wakeWord",
                            "wakeWordModelDirName",
                            "wakeWordModelUrl",
                            "useClipboard",
                            "copyToClipboard",
                            "restoreClipboard",
                            "startMinimized",
                            "pasteDelayMs",
                            "overlayOpacity",
                            "asrProviderId",
                            "hotwords",
                            "regexReplacements",
                            "ttsProvider",
                            "ttsEdgeVoice",
                            "preferAccessibilityOverOcr",
                            "ocrEnglishWordsOnly",
                            "llmProviderId",
                            "llmSystemPrompt",
                            "llmUserPrompt",
                            "llmHistoryRounds",
                            "assistantZennyTools",
                            "assistantShellTool",
                            "assistantShellApproval",
                            "assistantReasoningEffort",
                            "assistantMaxIterations",
                            "mcpServers"})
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
