#include "application_service.h"

#include "app_config.h"
#include "core/application_api.h"
#include "core/config_api.h"
#include "hotkey_keys.h"
#include "voice_pipeline_controller.h"

#include <algorithm>
#include <cmath>

namespace zenny
{

namespace
{

ToolResult failure(const std::string &message)
{
    return {.success = false, .message = message};
}

ToolResult success(const std::string &message, nlohmann::json data = {})
{
    return {.success = true, .message = message, .data = std::move(data)};
}

bool hasString(const nlohmann::json &obj, const char *key)
{
    return obj.contains(key) && obj.at(key).is_string();
}

} // namespace

ApplicationService &ApplicationService::instance()
{
    static ApplicationService service;
    return service;
}

nlohmann::json ApplicationService::getAppState() const
{
    const auto &config = appConfig();
    const auto &settings = config.settings;
    return {
        {"language", settings.language},
        {"theme", settings.theme},
        {"activeMode", settings.activeMode},
        {"triggerHotkey", settings.triggerHotkey},
        {"modeSwitchHotkey", settings.modeSwitchHotkey},
        {"revisionHotkey", settings.revisionHotkey},
        {"useClipboard", settings.useClipboard},
        {"copyToClipboard", settings.copyToClipboard},
        {"restoreClipboard", settings.restoreClipboard},
        {"startMinimized", settings.startMinimized},
        {"pasteDelayMs", settings.pasteDelayMs},
        {"overlayOpacity", settings.overlayOpacity},
        {"asrProviderId", settings.asrProviderId},
        {"llmProviderId", settings.llmProviderId},
        {"ocrProviderId", settings.ocrProviderId},
        {"ttsProvider", settings.ttsProvider},
        {"apiServerEnabled", settings.apiServerEnabled},
        {"listening", VoicePipelineController::instance()
                          ? VoicePipelineController::instance()->isListening()
                          : false},
    };
}

nlohmann::json ApplicationService::listTools() const
{
    return nlohmann::json::array({
        {{"name", "get_app_state"},
         {"description", "Read the current Zenny application state."},
         {"side_effect", false}},
        {{"name", "update_config"},
         {"description", "Update validated application settings."},
         {"side_effect", true}},
        {{"name", "reset_config"},
         {"description", "Restore all application settings to defaults."},
         {"side_effect", true},
         {"requires_confirmation", true}},
    });
}

ToolResult ApplicationService::updateConfig(const nlohmann::json &arguments)
{
    const auto validation = core::validateConfigPatch(arguments);
    if (!validation.success) {
        return failure(validation.error);
    }

    auto settings = appConfig().settings;
    for (const auto &[key, value] : arguments.items()) {
        if (key == "language" || key == "theme" || key == "activeMode") {
            if (!value.is_string()) {
                return failure(key + " must be a string");
            }
            const auto text = value.get<std::string>();
            if (key == "language" && text != "system" && text != "zh" &&
                text != "en")
            {
                return failure("language must be system, zh, or en");
            }
            if (key == "theme" && text != "system" && text != "light" &&
                text != "dark")
            {
                return failure("theme must be system, light, or dark");
            }
            if (key == "activeMode" && text != "asr_only" &&
                text != "asr_llm" && text != "asr_llm_ocr")
            {
                return failure("activeMode is not supported");
            }
            if (key == "language") {
                settings.language = text;
            }
            if (key == "theme") {
                settings.theme = text;
            }
            if (key == "activeMode") {
                settings.activeMode = text;
            }
            continue;
        }
        if (key == "triggerHotkey" || key == "modeSwitchHotkey" ||
            key == "revisionHotkey")
        {
            if (!hasString(arguments, key.c_str())) {
                return failure(key + " must be a string");
            }
            const auto text = value.get<std::string>();
            if (!text.empty() &&
                canonicalSingleKeyName(QString::fromStdString(text))
                    .isEmpty() &&
                text.find('+') == std::string::npos)
            {
                return failure(key + " is not a valid shortcut");
            }
            if (key == "triggerHotkey") {
                settings.triggerHotkey = text;
            }
            if (key == "modeSwitchHotkey") {
                settings.modeSwitchHotkey = text;
            }
            if (key == "revisionHotkey") {
                settings.revisionHotkey = text;
            }
            continue;
        }
        if (key == "useClipboard" || key == "copyToClipboard" ||
            key == "restoreClipboard" || key == "startMinimized")
        {
            if (!value.is_boolean()) {
                return failure(key + " must be boolean");
            }
            if (key == "useClipboard") {
                settings.useClipboard = value;
            }
            if (key == "copyToClipboard") {
                settings.copyToClipboard = value;
            }
            if (key == "restoreClipboard") {
                settings.restoreClipboard = value;
            }
            if (key == "startMinimized") {
                settings.startMinimized = value;
            }
            continue;
        }
        if (key == "pasteDelayMs") {
            if (!value.is_number_integer()) {
                return failure(key + " must be an integer");
            }
            const int ms = value.get<int>();
            if (ms < 0 || ms > 5000) {
                return failure("pasteDelayMs must be 0..5000");
            }
            settings.pasteDelayMs = ms;
            continue;
        }
        if (key == "overlayOpacity") {
            if (!value.is_number()) {
                return failure(key + " must be a number");
            }
            const double opacity = value.get<double>();
            if (!std::isfinite(opacity) || opacity < 0.1 || opacity > 1.0) {
                return failure("overlayOpacity must be 0.1..1.0");
            }
            settings.overlayOpacity = opacity;
            continue;
        }
        return failure("configuration field is not exposed: " + key);
    }

    appConfig().settings = std::move(settings);
    markConfigDirty();
    return success("Configuration updated", getAppState());
}

ToolResult ApplicationService::executeTool(const std::string &name,
                                           const nlohmann::json &arguments)
{
    if (name == "reset_config") {
        if (!arguments.is_object() || !arguments.value("confirmed", false)) {
            return failure("reset_config requires confirmed=true");
        }
        return resetAppConfigToDefaults()
                   ? success("Configuration reset to defaults", getAppState())
                   : failure("Failed to save default configuration");
    }
    core::ApplicationApi api([this] { return getAppState(); },
                             [this](const nlohmann::json &patch) {
                                 auto result = updateConfig(patch);
                                 return core::ApiResult{
                                     result.success, std::move(result.message),
                                     std::move(result.data)};
                             });
    auto result = api.execute(name, arguments);
    return {result.success, std::move(result.message), std::move(result.data)};
}

} // namespace zenny
