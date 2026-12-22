#include "config_api.h"
#include <cmath>
#include <regex>
#include <set>
#include <utility>

namespace zenny::core
{
std::expected<AppSettings, std::string>
applyConfigPatch(const AppConfigData &config, const nlohmann::json &patch)
{
    if (const auto valid = validateConfigPatch(patch); !valid) {
        return std::unexpected(valid.error());
    }
    if (patch.contains("asrProviderId") &&
        !config.asrPresets.contains(
            patch.at("asrProviderId").get<std::string>()))
    {
        return std::unexpected("unknown ASR provider");
    }
    if (patch.contains("llmProviderId") &&
        !config.llmPresets.contains(
            patch.at("llmProviderId").get<std::string>()))
    {
        return std::unexpected("unknown LLM provider");
    }
    auto settings = config.settings;
    const auto assign = [&]<typename T>(const char *key, T &target) {
        if (const auto it = patch.find(key); it != patch.end()) {
            target = it->get<T>();
        }
    };
    assign("language", settings.language);
    assign("theme", settings.theme);
    assign("activeMode", settings.activeMode);
    assign("triggerHotkey", settings.triggerHotkey);
    assign("revisionHotkey", settings.revisionHotkey);
    assign("screenshotHotkey", settings.screenshotHotkey);
    assign("screenshotFormat", settings.screenshotFormat);
    assign("recordingQuality", settings.recordingQuality);
    assign("recordingCodec", settings.recordingCodec);
    assign("recordingAudioSource", settings.recordingAudioSource);
    assign("recordingMouseHighlight", settings.recordingMouseHighlight);
    assign("recordingKeyboardDisplay", settings.recordingKeyboardDisplay);
    assign("voiceControlKeywordsEnabled", settings.voiceControlKeywordsEnabled);
    assign("voiceStopAsrKeyword", settings.voiceStopAsrKeyword);
    assign("voiceStopLlmKeyword", settings.voiceStopLlmKeyword);
    assign("voiceStopOcrLlmKeyword", settings.voiceStopOcrLlmKeyword);
    assign("voiceSendKeyword", settings.voiceSendKeyword);
    assign("wakeWordEnabled", settings.wakeWordEnabled);
    assign("wakeWordLanguage", settings.wakeWordLanguage);
    assign("wakeWord", settings.wakeWord);
    assign("wakeWordModelDirName", settings.wakeWordModelDirName);
    assign("wakeWordModelUrl", settings.wakeWordModelUrl);
    assign("useClipboard", settings.useClipboard);
    assign("copyToClipboard", settings.copyToClipboard);
    assign("restoreClipboard", settings.restoreClipboard);
    assign("startMinimized", settings.startMinimized);
    assign("pasteDelayMs", settings.pasteDelayMs);
    assign("overlayOpacity", settings.overlayOpacity);
    assign("asrProviderId", settings.asrProviderId);
    assign("hotwords", settings.hotwords);
    if (const auto it = patch.find("regexReplacements"); it != patch.end()) {
        settings.regexReplacements.clear();
        for (const auto &item : *it) {
            settings.regexReplacements.push_back(
                {item.at("pattern").get<std::string>(),
                 item.at("replacement").get<std::string>()});
        }
    }
    assign("llmProviderId", settings.llmProviderId);
    assign("llmSystemPrompt", settings.llmSystemPrompt);
    assign("llmUserPrompt", settings.llmUserPrompt);
    assign("llmHistoryRounds", settings.llmHistoryRounds);
    assign("preferAccessibilityOverOcr", settings.preferAccessibilityOverOcr);
    assign("ocrEnglishWordsOnly", settings.ocrEnglishWordsOnly);
    assign("ttsProvider", settings.ttsProvider);
    assign("ttsEdgeVoice", settings.ttsEdgeVoice);
    return settings;
}

std::expected<void, std::string>
validateConfigPatch(const nlohmann::json &patch)
{
    const auto fail = [](std::string error) {
        return std::unexpected(std::move(error));
    };
    if (!patch.is_object() || patch.empty()) {
        return fail("update_config requires a non-empty object");
    }
    for (const auto &[key, value] : patch.items()) {
        if (key == "language" || key == "theme" || key == "activeMode") {
            if (!value.is_string()) {
                return fail(key + " must be a string");
            }
            const std::set<std::string> allowed =
                key == "language" ? std::set<std::string>{"system", "zh", "en"}
                : key == "theme"
                    ? std::set<std::string>{"system", "light", "dark"}
                    : std::set<std::string>{"asr_only", "asr_llm",
                                            "asr_llm_ocr"};
            if (!allowed.contains(value.get<std::string>())) {
                return fail(key + " is not supported");
            }
        }
        else if (key == "asrProviderId" || key == "llmProviderId") {
            if (!value.is_string() || value.get<std::string>().empty()) {
                return fail(key + " must be a non-empty string");
            }
        }
        else if (key == "llmSystemPrompt" || key == "llmUserPrompt") {
            if (!value.is_string() ||
                value.get_ref<const std::string &>().size() > 16000 ||
                value.get_ref<const std::string &>().find('\0') !=
                    std::string::npos)
            {
                return fail(key + " must be a string of at most 16000 bytes "
                                  "without null characters");
            }
        }
        else if (key == "hotwords") {
            if (!value.is_array() || value.size() > 1000) {
                return fail(
                    "hotwords must be an array of at most 1000 strings");
            }
            for (const auto &word : value) {
                if (!word.is_string() ||
                    word.get_ref<const std::string &>().size() > 256 ||
                    word.get_ref<const std::string &>().find_first_of("\r\n") !=
                        std::string::npos)
                {
                    return fail("each hotword must be a single-line string of "
                                "at most 256 bytes");
                }
            }
        }
        else if (key == "regexReplacements") {
            if (!value.is_array() || value.size() > 200) {
                return fail(
                    "regexReplacements must be an array of at most 200 rules");
            }
            for (const auto &item : value) {
                if (!item.is_object() || !item.contains("pattern") ||
                    !item.contains("replacement") ||
                    !item.at("pattern").is_string() ||
                    !item.at("replacement").is_string())
                {
                    return fail("each regex replacement rule must have string "
                                "pattern and replacement");
                }
                const auto &pattern =
                    item.at("pattern").get_ref<const std::string &>();
                const auto &replacement =
                    item.at("replacement").get_ref<const std::string &>();
                if (pattern.empty() || pattern.size() > 512 ||
                    replacement.size() > 512)
                {
                    return fail("regex pattern must be 1..512 bytes and "
                                "replacement at most 512 bytes");
                }
                try {
                    (void)std::regex(pattern, std::regex_constants::ECMAScript);
                }
                catch (const std::regex_error &error) {
                    return fail(std::string("invalid regex '") + pattern +
                                "': " + error.what());
                }
            }
        }
        else if (key == "ttsProvider") {
            if (!value.is_string() || (value != "edge" && value != "melo")) {
                return fail("ttsProvider must be edge or melo");
            }
        }
        else if (key == "ttsEdgeVoice") {
            if (!value.is_string() ||
                value.get_ref<const std::string &>().empty() ||
                value.get_ref<const std::string &>().size() > 128 ||
                value.get_ref<const std::string &>().find_first_of("\r\n") !=
                    std::string::npos)
            {
                return fail("ttsEdgeVoice must be a non-empty single-line "
                            "string of at most 128 bytes");
            }
        }
        else if (key == "screenshotFormat") {
            if (!value.is_string() ||
                (value != "webp" && value != "png" && value != "jpeg"))
            {
                return fail("screenshotFormat must be webp, png, or jpeg");
            }
        }
        else if (key == "recordingQuality") {
            if (!value.is_string() || (value != "original" && value != "high" &&
                                       value != "medium" && value != "low"))
            {
                return fail("recordingQuality must be original, high, medium, "
                            "or low");
            }
        }
        else if (key == "recordingCodec") {
            if (!value.is_string() || (value != "h264" && value != "h265")) {
                return fail("recordingCodec must be h264 or h265");
            }
        }
        else if (key == "recordingAudioSource") {
            if (!value.is_string() ||
                (value != "none" && value != "system" &&
                 value != "microphone" && value != "mixed"))
            {
                return fail("recordingAudioSource must be none, system, "
                            "microphone, or mixed");
            }
        }
        else if (key == "recordingMouseHighlight" ||
                 key == "recordingKeyboardDisplay")
        {
            if (!value.is_boolean()) {
                return fail(key + " must be boolean");
            }
        }
        else if (key == "wakeWordLanguage") {
            if (!value.is_string() || (value != "zh" && value != "en")) {
                return fail("wakeWordLanguage must be 'zh' or 'en'");
            }
        }
        else if (key == "triggerHotkey" || key == "revisionHotkey" ||
                 key == "screenshotHotkey" || key == "voiceStopAsrKeyword" ||
                 key == "voiceStopLlmKeyword" ||
                 key == "voiceStopOcrLlmKeyword" || key == "voiceSendKeyword" ||
                 key == "wakeWord" || key == "wakeWordModelDirName" ||
                 key == "wakeWordModelUrl")
        {
            if (!value.is_string()) {
                return fail(key + " must be a string");
            }
        }
        else if (key == "useClipboard" || key == "copyToClipboard" ||
                 key == "restoreClipboard" || key == "startMinimized" ||
                 key == "preferAccessibilityOverOcr" ||
                 key == "ocrEnglishWordsOnly" ||
                 key == "voiceControlKeywordsEnabled" ||
                 key == "wakeWordEnabled")
        {
            if (!value.is_boolean()) {
                return fail(key + " must be boolean");
            }
        }
        else if (key == "pasteDelayMs") {
            if (!value.is_number_integer() || value < 0 || value > 5000) {
                return fail(
                    "pasteDelayMs must be an integer between 0 and 5000");
            }
        }
        else if (key == "llmHistoryRounds") {
            if (!value.is_number_integer() || value < 0 || value > 100) {
                return fail(
                    "llmHistoryRounds must be an integer between 0 and 100");
            }
        }
        else if (key == "overlayOpacity") {
            if (!value.is_number()) {
                return fail("overlayOpacity must be a number");
            }
            const double opacity = value.get<double>();
            if (!std::isfinite(opacity) || opacity < 0.1 || opacity > 1.0) {
                return fail("overlayOpacity must be between 0.1 and 1.0");
            }
        }
        else {
            return fail("configuration field is not exposed: " + key);
        }
    }
    return {};
}
} // namespace zenny::core
