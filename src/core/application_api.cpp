#include "application_api.h"
#include "config_api.h"
#include <algorithm>
#include <cctype>

#include <utility>

namespace zenny::core
{
nlohmann::json assistantConfigState(const nlohmann::json &state)
{
    using ValueType = nlohmann::json::value_t;
    const auto expectedFields = {
        std::pair{"language", ValueType::string},
        std::pair{"theme", ValueType::string},
        std::pair{"activeMode", ValueType::string},
        std::pair{"triggerHotkey", ValueType::string},
        std::pair{"revisionHotkey", ValueType::string},
        std::pair{"screenshotHotkey", ValueType::string},
        std::pair{"screenshotFormat", ValueType::string},
        std::pair{"recordingQuality", ValueType::string},
        std::pair{"recordingCodec", ValueType::string},
        std::pair{"recordingAudioSource", ValueType::string},
        std::pair{"recordingMouseHighlight", ValueType::boolean},
        std::pair{"recordingKeyboardDisplay", ValueType::boolean},
        std::pair{"voiceControlKeywordsEnabled", ValueType::boolean},
        std::pair{"wakeWordEnabled", ValueType::boolean},
        std::pair{"wakeWordLanguage", ValueType::string},
        std::pair{"useClipboard", ValueType::boolean},
        std::pair{"copyToClipboard", ValueType::boolean},
        std::pair{"restoreClipboard", ValueType::boolean},
        std::pair{"startMinimized", ValueType::boolean},
        std::pair{"ttsProvider", ValueType::string},
        std::pair{"ttsEdgeVoice", ValueType::string},
        std::pair{"preferAccessibilityOverOcr", ValueType::boolean},
        std::pair{"ocrEnglishWordsOnly", ValueType::boolean},
    };

    auto result = nlohmann::json::object();
    for (const auto &[key, type] : expectedFields) {
        if (const auto it = state.find(key);
            it != state.end() && it->type() == type)
        {
            result[key] = *it;
        }
    }
    for (const auto *key :
         {"pasteDelayMs", "llmHistoryRounds", "assistantMaxIterations"})
    {
        if (const auto it = state.find(key);
            it != state.end() && it->is_number_integer())
        {
            result[key] = *it;
        }
    }
    if (const auto it = state.find("overlayOpacity");
        it != state.end() && it->is_number())
    {
        result["overlayOpacity"] = *it;
    }
    return result;
}

bool authorizeBearer(std::string_view authorization, std::string_view apiKey)
{
    if (apiKey.empty()) {
        return true;
    }
    constexpr std::string_view prefix = "bearer ";
    return authorization.size() == prefix.size() + apiKey.size() &&
           std::ranges::equal(authorization.substr(0, prefix.size()), prefix,
                              [](unsigned char a, unsigned char b) {
                                  return std::tolower(a) == b;
                              }) &&
           authorization.substr(prefix.size()) == apiKey;
}

bool isJsonContentType(std::string_view contentType)
{
    contentType = contentType.substr(0, contentType.find(';'));
    const auto first = contentType.find_first_not_of(" \t");
    if (first == std::string_view::npos) {
        return false;
    }
    contentType = contentType.substr(
        first, contentType.find_last_not_of(" \t") - first + 1);
    constexpr std::string_view expected = "application/json";
    return contentType.size() == expected.size() &&
           std::ranges::equal(contentType, expected,
                              [](unsigned char a, unsigned char b) {
                                  return std::tolower(a) == b;
                              });
}

ApplicationApi::ApplicationApi(ReadState readState, ApplyPatch applyPatch,
                               ResetConfig resetConfig,
                               SearchHistory searchHistory)
    : m_readState(std::move(readState)), m_applyPatch(std::move(applyPatch)),
      m_resetConfig(std::move(resetConfig)),
      m_searchHistory(std::move(searchHistory))
{
}

void ApplicationApi::setSearchHistory(SearchHistory searchHistory)
{
    m_searchHistory = std::move(searchHistory);
}

ApiResult ApplicationApi::execute(const std::string &operation,
                                  const nlohmann::json &args) const
{
    if (operation == "get_app_state") {
        return ApiResponse{"Current application state", m_readState()};
    }
    if (operation == "update_config") {
        const auto validation = validateConfigPatch(args);
        if (!validation) {
            return std::unexpected(validation.error());
        }
        return m_applyPatch(args);
    }
    if (operation == "reset_config") {
        if (!args.is_object() || !args.value("confirmed", false)) {
            return std::unexpected("reset_config requires confirmed=true");
        }
        if (!m_resetConfig) {
            return std::unexpected("reset_config is not available");
        }
        return m_resetConfig();
    }
    if (operation == "search_history") {
        if (!m_searchHistory) {
            return std::unexpected("search_history is not available");
        }
        return m_searchHistory(args);
    }
    return std::unexpected("Unknown operation: " + operation);
}

} // namespace zenny::core
