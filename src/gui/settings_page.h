#pragma once

#include "../core/config_store.h"
#include "../core/model_installer.h"

#include <Raven.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace zenny::gui
{
class SettingsPage final
{
public:
    SettingsPage(std::shared_ptr<core::ConfigStore> configStore,
                 std::function<void()> onSaved = {}, int initialThemeIndex = 0,
                 std::function<void(int)> onThemeChanged = {},
                 std::function<void()> onLanguageChanged = {});
    ~SettingsPage();

    SettingsPage(const SettingsPage &) = delete;
    SettingsPage &operator=(const SettingsPage &) = delete;

    Rid rootWidget() const
    {
        return m_root;
    }

    void setUiScaleCallback(std::function<void(float)> callback);
    void setUiScaleValue(float scale);

    void loadFromStore();
    void selectCategory(int categoryIndex);
    void refreshTheme();
    void refreshLocale();

private:
    void buildUi();
    void populateModeCombo();
    void populateApiFormatCombo();
    void populateLanguageCombo();
    void populateCaptureCombos();
    void populateTtsProviderCombo();
    void populateEdgeVoiceCombo();
    void updateModelInstallStatus();
    void refreshAsrOnlineFields();
    void startAsrDownload();
    void startMeloDownload();
    void startWakeDownload();
    void pollInstallProgress();
    void stopInstallTimer();
    bool isModelInstalled(const std::string &directory,
                          const std::vector<std::string> &requiredFiles) const;
    void onProviderSelected(int index);
    void startHotkeyRecord(Rid input, Rid button);
    void stopHotkeyRecord();
    int handleHotkeyEvent(const REvent *event);
    void fetchModels();
    void fetchAsrModels();
    void startModelFetch(bool asr);
    void pollFetchModels();
    void stopFetchTimer();
    void onThemeSelected(int index);
    void onLanguageSelected(int index);
    void updateUiScaleLabel(float value);
    void updateOpacityLabel(float value);
    void updateTokenStatsLabel();
    void resetLlmPrompts();
    void selectPromptTab(int index);
    void selectSpeechTab(int index);
    void selectDesktopTab(int index);
    void stylePromptTabs();
    void styleSpeechTabs();
    void styleDesktopTabs();
    void styleSegmentedTabBar(Rid bar, const std::vector<Rid> &buttons,
                              int activeIndex);
    void resetHotkeys();
    void openAddMcpServerDialog();
    void saveSettings();

    std::shared_ptr<core::ConfigStore> m_configStore;
    std::function<void()> m_onSaved;
    int m_themeIndex = 0;
    std::function<void(int)> m_onThemeChanged;
    std::function<void()> m_onLanguageChanged;
    std::function<void(float)> m_onUiScaleChanged;
    float m_uiScale = 1.0f;
    bool m_suppressUiScaleCallback = false;
    std::vector<std::string> m_asrIds;
    std::vector<std::string> m_providerIds;
    std::vector<Rid> m_sectionCards;
    std::vector<Rid> m_mutedLabels;
    core::ModelInstaller m_installer;
    Rid m_installTimer = R_INVALID_ID;
    std::string m_activeInstallTarget;

    // Hotkey recording state
    Rid m_recordingInput = R_INVALID_ID;
    Rid m_recordingButton = R_INVALID_ID;
    RKey m_pendingModifierKey = R_KEY_UNKNOWN;

    // Model list fetching state
    struct FetchModelsResult
    {
        bool ok = false;
        std::vector<std::string> models;
        std::string error;
    };

    std::mutex m_fetchMutex;
    std::optional<FetchModelsResult> m_pendingModels;
    bool m_fetchTargetAsr = false;
    std::string m_fetchProviderId;
    std::jthread m_fetchWorker;
    Rid m_fetchTimer = R_INVALID_ID;

    Rid m_root = R_INVALID_ID;
    Rid m_switcher = R_INVALID_ID;
    Rid m_statusLabel = R_INVALID_ID;
    Rid m_themeCombo = R_INVALID_ID;
    Rid m_languageCombo = R_INVALID_ID;
    Rid m_uiScaleSlider = R_INVALID_ID;
    Rid m_uiScaleValueLabel = R_INVALID_ID;
    Rid m_uiScaleHintLabel = R_INVALID_ID;

    // Mode & hotkeys
    Rid m_modeCombo = R_INVALID_ID;
    Rid m_triggerHotkeyInput = R_INVALID_ID;
    Rid m_recordTriggerBtn = R_INVALID_ID;
    Rid m_revisionHotkeyInput = R_INVALID_ID;
    Rid m_recordRevisionBtn = R_INVALID_ID;
    Rid m_screenshotHotkeyInput = R_INVALID_ID;
    Rid m_recordScreenshotBtn = R_INVALID_ID;

    // Voice control keywords
    Rid m_keywordsEnabledCheck = R_INVALID_ID;
    Rid m_stopAsrKeywordInput = R_INVALID_ID;
    Rid m_stopLlmKeywordInput = R_INVALID_ID;
    Rid m_stopOcrLlmKeywordInput = R_INVALID_ID;
    Rid m_sendKeywordInput = R_INVALID_ID;
    Rid m_wakeWordEnabledCheck = R_INVALID_ID;
    Rid m_wakeLangCombo = R_INVALID_ID;
    Rid m_wakeWordInput = R_INVALID_ID;
    Rid m_wakeModelStatus = R_INVALID_ID;
    Rid m_downloadWakeModelBtn = R_INVALID_ID;
    Rid m_regexEditor = R_INVALID_ID;

    // LLM settings
    Rid m_providerCombo = R_INVALID_ID;
    Rid m_apiFormatCombo = R_INVALID_ID;
    Rid m_modelCombo = R_INVALID_ID;
    Rid m_fetchModelsBtn = R_INVALID_ID;
    Rid m_endpointInput = R_INVALID_ID;
    Rid m_apiKeyInput = R_INVALID_ID;
    Rid m_llmSystemPromptEditor = R_INVALID_ID;
    Rid m_llmUserPromptEditor = R_INVALID_ID;
    Rid m_promptTabBar = R_INVALID_ID;
    Rid m_promptTabSystemBtn = R_INVALID_ID;
    Rid m_promptTabUserBtn = R_INVALID_ID;
    Rid m_promptTabHotwordsBtn = R_INVALID_ID;
    Rid m_promptTabRegexBtn = R_INVALID_ID;
    Rid m_promptResetBtn = R_INVALID_ID;
    Rid m_addMcpServerBtn = R_INVALID_ID;
    Rid m_promptSwitcher = R_INVALID_ID;
    int m_promptTabIndex = 0;

    Rid m_speechTabBar = R_INVALID_ID;
    Rid m_speechTabAsrBtn = R_INVALID_ID;
    Rid m_speechTabTtsBtn = R_INVALID_ID;
    Rid m_speechTabWakeBtn = R_INVALID_ID;
    Rid m_speechSwitcher = R_INVALID_ID;
    int m_speechTabIndex = 0;

    Rid m_desktopTabBar = R_INVALID_ID;
    Rid m_desktopTabHotkeysBtn = R_INVALID_ID;
    Rid m_desktopTabInputBtn = R_INVALID_ID;
    Rid m_desktopTabPostBtn = R_INVALID_ID;
    Rid m_desktopSwitcher = R_INVALID_ID;
    Rid m_resetHotkeysBtn = R_INVALID_ID;
    int m_desktopTabIndex = 0;
    Rid m_llmHistoryRoundsInput = R_INVALID_ID;
    Rid m_assistantMaxIterationsInput = R_INVALID_ID;
    Rid m_assistantZennyToolsCheck = R_INVALID_ID;
    Rid m_assistantShellToolCheck = R_INVALID_ID;
    Rid m_assistantShellConfirmCheck = R_INVALID_ID;
    Rid m_mcpServersEditor = R_INVALID_ID;
    Rid m_tokenStatsLabel = R_INVALID_ID;

    // Speech (ASR / TTS)
    Rid m_asrCombo = R_INVALID_ID;
    Rid m_asrInstallRow = R_INVALID_ID;
    Rid m_asrInstallStatus = R_INVALID_ID;
    Rid m_downloadAsrBtn = R_INVALID_ID;
    Rid m_asrEndpointRow = R_INVALID_ID;
    Rid m_asrApiKeyRow = R_INVALID_ID;
    Rid m_asrModelRow = R_INVALID_ID;
    Rid m_asrEndpointInput = R_INVALID_ID;
    Rid m_asrApiKeyInput = R_INVALID_ID;
    Rid m_asrModelCombo = R_INVALID_ID;
    Rid m_fetchAsrModelsBtn = R_INVALID_ID;
    Rid m_hotwordsEditor = R_INVALID_ID;
    Rid m_ttsProviderCombo = R_INVALID_ID;
    Rid m_ttsEdgeVoiceCombo = R_INVALID_ID;
    Rid m_ttsMeloStatus = R_INVALID_ID;
    Rid m_downloadMeloBtn = R_INVALID_ID;

    // Overlay & behavior
    Rid m_opacitySlider = R_INVALID_ID;
    Rid m_opacityValueLabel = R_INVALID_ID;
    Rid m_pasteDelayInput = R_INVALID_ID;
    Rid m_useClipboardCheck = R_INVALID_ID;
    Rid m_copyClipboardCheck = R_INVALID_ID;
    Rid m_restoreClipboardCheck = R_INVALID_ID;
    Rid m_preferAccessibilityCheck = R_INVALID_ID;
    Rid m_ocrEnglishOnlyCheck = R_INVALID_ID;
    Rid m_startMinimizedCheck = R_INVALID_ID;

    // Capture & recording
    Rid m_screenshotFormatCombo = R_INVALID_ID;
};
} // namespace zenny::gui
