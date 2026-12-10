#include "application_service.h"

#include "../core/application_api.h"
#include "../core/config_api.h"
#include "app_config.h"
#include "voice_pipeline_controller.h"

namespace zenny
{

namespace
{

core::ApiResult failure(const std::string &message)
{
    return std::unexpected(message);
}

core::ApiResult success(const std::string &message, nlohmann::json data = {})
{
    return core::ApiResponse{message, std::move(data)};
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
        {"hotwords", settings.hotwords},
        {"llmProviderId", settings.llmProviderId},
        {"llmSystemPrompt", settings.llmSystemPrompt},
        {"llmUserPrompt", settings.llmUserPrompt},
        {"ocrProviderId", settings.ocrProviderId},
        {"ttsProvider", settings.ttsProvider},
        {"ttsEdgeVoice", settings.ttsEdgeVoice},
        {"ocrEnglishWordsOnly", settings.ocrEnglishWordsOnly},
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

core::ApiResult
ApplicationService::updateConfig(const nlohmann::json &arguments)
{
    auto settings = core::applyConfigPatch(appConfig(), arguments);
    if (!settings) {
        return failure(settings.error());
    }
    const bool asrChanged =
        arguments.contains("asrProviderId") || arguments.contains("hotwords");
    auto *controller = VoicePipelineController::instance();
    if (asrChanged && controller && controller->stage() != PipelineStage::Idle)
    {
        return failure(
            "cannot change ASR settings while the voice pipeline is active");
    }
    appConfig().settings = std::move(*settings);
    markConfigDirty();
    if (asrChanged && controller &&
        controller->isSpeechRecognitionModelLoaded())
    {
        controller->loadSpeechRecognitionModel(
            appConfig().asrPresets.at(appConfig().settings.asrProviderId));
        if (!controller->isSpeechRecognitionModelLoaded()) {
            return failure(
                "ASR settings updated, but the model could not be loaded");
        }
    }
    return success("Configuration updated", getAppState());
}

core::ApiResult ApplicationService::executeTool(const std::string &name,
                                                const nlohmann::json &arguments)
{
    core::ApplicationApi api(
        [this] { return getAppState(); },
        [this](const nlohmann::json &patch) { return updateConfig(patch); },
        [this] {
            auto *controller = VoicePipelineController::instance();
            if (controller && controller->stage() != PipelineStage::Idle) {
                return failure(
                    "cannot reset settings while the voice pipeline is active");
            }
            const bool reloadAsr =
                controller && controller->isSpeechRecognitionModelLoaded();
            if (!resetAppConfigToDefaults()) {
                return failure("Failed to save default configuration");
            }
            if (reloadAsr) {
                controller->loadSpeechRecognitionModel(
                    appConfig().asrPresets.at(
                        appConfig().settings.asrProviderId));
                if (!controller->isSpeechRecognitionModelLoaded()) {
                    return failure("Configuration reset, but the ASR model "
                                   "could not be loaded");
                }
            }
            if (controller) {
                controller->reloadOcrRecognizer();
            }
            return success("Configuration reset to defaults", getAppState());
        });
    return api.execute(name, arguments);
}

} // namespace zenny
