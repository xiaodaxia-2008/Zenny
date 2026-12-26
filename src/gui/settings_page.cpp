#include "settings_page.h"
#include "theme_manager.h"
#include "xml_loader.h"

#include "../core/app_data_dir.h"
#include "../core/http_client.h"
#include "../core/llm_service.h"
#include "../core/wake_word_service.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <utility>

namespace zenny::gui
{
namespace
{
constexpr std::array<const char *, 3> kModeIds = {
    "asr_only",
    "asr_llm",
    "asr_llm_ocr",
};

constexpr std::array<const char *, 3> kModeLabelKeys = {
    "settings.mode.asr_only",
    "settings.mode.asr_llm",
    "settings.mode.asr_llm_ocr",
};

constexpr std::array<const char *, 3> kLanguageIds = {
    "system",
    "zh",
    "en",
};

constexpr std::array<const char *, 3> kLanguageLabelKeys = {
    "settings.lang.system",
    "settings.lang.zh",
    "settings.lang.en",
};

constexpr std::array<const char *, 2> kTtsProviderIds = {
    "edge",
    "melo",
};

constexpr std::array<const char *, 2> kTtsProviderLabelKeys = {
    "settings.speech.tts_edge",
    "settings.speech.tts_melo",
};

constexpr std::array<const char *, 3> kScreenshotFormatIds = {
    "webp",
    "png",
    "jpeg",
};

constexpr std::array<const char *, 3> kScreenshotFormatLabelKeys = {
    "settings.capture.format_webp",
    "settings.capture.format_png",
    "settings.capture.format_jpeg",
};

constexpr std::array<const char *, 13> kEdgeVoices = {
    "zh-CN-XiaoxiaoNeural",
    "zh-CN-YunxiNeural",
    "zh-CN-YunjianNeural",
    "zh-CN-XiaoyiNeural",
    "zh-CN-YunyangNeural",
    "zh-CN-liaoning-XiaobeiNeural",
    "zh-CN-shaanxi-XiaoniNeural",
    "zh-TW-HsiaoChenNeural",
    "zh-HK-HiuMaanNeural",
    "en-US-JennyNeural",
    "en-US-GuyNeural",
    "en-US-AriaNeural",
    "ja-JP-NanamiNeural",
};

std::string keyToHotkeyName(RKey key)
{
    if (key >= R_KEY_A && key <= R_KEY_Z) {
        return std::string(1, static_cast<char>(key));
    }
    if (key >= R_KEY_0 && key <= R_KEY_9) {
        return std::string(1, static_cast<char>(key));
    }
    if (key >= R_KEY_F1 && key <= R_KEY_F12) {
        return "F" + std::to_string(key - R_KEY_F1 + 1);
    }
    switch (key) {
    case R_KEY_SPACE:
        return "Space";
    case R_KEY_ENTER:
    case R_KEY_KP_ENTER:
        return "Enter";
    case R_KEY_TAB:
        return "Tab";
    case R_KEY_INSERT:
        return "Insert";
    case R_KEY_HOME:
        return "Home";
    case R_KEY_END:
        return "End";
    case R_KEY_PAGE_UP:
        return "PageUp";
    case R_KEY_PAGE_DOWN:
        return "PageDown";
    case R_KEY_UP:
        return "Up";
    case R_KEY_DOWN:
        return "Down";
    case R_KEY_LEFT:
        return "Left";
    case R_KEY_RIGHT:
        return "Right";
    case R_KEY_LEFT_CTRL:
        return "LeftCtrl";
    case R_KEY_RIGHT_CTRL:
        return "RightCtrl";
    case R_KEY_LEFT_ALT:
        return "LeftAlt";
    case R_KEY_RIGHT_ALT:
        return "RightAlt";
    case R_KEY_LEFT_SHIFT:
        return "LeftShift";
    case R_KEY_RIGHT_SHIFT:
        return "RightShift";
    default:
        return {};
    }
}

bool isModifierKey(RKey key)
{
    switch (key) {
    case R_KEY_LEFT_CTRL:
    case R_KEY_RIGHT_CTRL:
    case R_KEY_LEFT_ALT:
    case R_KEY_RIGHT_ALT:
    case R_KEY_LEFT_SHIFT:
    case R_KEY_RIGHT_SHIFT:
    case R_KEY_LEFT_SUPER:
    case R_KEY_RIGHT_SUPER:
        return true;
    default:
        return false;
    }
}

std::string formatRecordedHotkey(RKey key, Ruint modifiers)
{
    const std::string keyName = keyToHotkeyName(key);
    if (keyName.empty()) {
        return {};
    }
    if (isModifierKey(key)) {
        return keyName;
    }
    std::string result;
    if (modifiers & R_MOD_CTRL) {
        result += "Ctrl+";
    }
    if (modifiers & R_MOD_ALT) {
        result += "Alt+";
    }
    if (modifiers & R_MOD_SHIFT) {
        result += "Shift+";
    }
    if (modifiers & R_MOD_SUPER) {
        result += "Win+";
    }
    result += keyName;
    return result;
}

std::string deriveModelsUrl(std::string endpoint)
{
    while (!endpoint.empty() && endpoint.back() == '/') {
        endpoint.pop_back();
    }
    constexpr std::string_view kChatSuffix = "/chat/completions";
    constexpr std::string_view kCompSuffix = "/completions";
    constexpr std::string_view kInteractionsSuffix = "/interactions";
    if (endpoint.ends_with(kChatSuffix)) {
        endpoint.resize(endpoint.size() - kChatSuffix.size());
        return endpoint + "/models";
    }
    if (endpoint.ends_with(kCompSuffix)) {
        endpoint.resize(endpoint.size() - kCompSuffix.size());
        return endpoint + "/models";
    }
    if (endpoint.ends_with(kInteractionsSuffix)) {
        endpoint.resize(endpoint.size() - kInteractionsSuffix.size());
        return endpoint + "/models";
    }
    if (endpoint.ends_with("/models")) {
        return endpoint;
    }
    return endpoint + "/models";
}

// Gemini's model list does not expose input modalities, so keep the models
// that plausibly accept audio and drop speech synthesis, image, music and
// other non-ASR families.
bool looksLikeSpeechModel(std::string_view id, std::string_view displayName,
                          std::string_view description)
{
    std::string haystack;
    haystack.reserve(id.size() + displayName.size() + description.size() + 2);
    haystack.append(id)
        .append(" ")
        .append(displayName)
        .append(" ")
        .append(description);
    std::transform(
        haystack.begin(), haystack.end(), haystack.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    static constexpr std::array<std::string_view, 12> kRejected = {
        "tts",          "text-to-speech", "image",    "nano-banana",
        "lyria",        "music",          "robotics", "computer-use",
        "computer use", "embedding",      "aqa",      "gemma"};
    return std::none_of(kRejected.begin(), kRejected.end(),
                        [&](std::string_view token) {
                            return haystack.find(token) != std::string::npos;
                        });
}

} // namespace

SettingsPage::SettingsPage(std::shared_ptr<core::ConfigStore> configStore,
                           std::function<void()> onSaved, int initialThemeIndex,
                           std::function<void(int)> onThemeChanged,
                           std::function<void()> onLanguageChanged)
    : m_configStore(std::move(configStore)), m_onSaved(std::move(onSaved)),
      m_themeIndex(initialThemeIndex),
      m_onThemeChanged(std::move(onThemeChanged)),
      m_onLanguageChanged(std::move(onLanguageChanged))
{
    buildUi();
    loadFromStore();
}

SettingsPage::~SettingsPage()
{
    stopHotkeyRecord();
    stopInstallTimer();
    stopFetchTimer();
    m_installer.cancel();
    if (m_fetchWorker.joinable()) {
        m_fetchWorker.request_stop();
        m_fetchWorker.join();
    }
    Raction_unbind("settings.reload");
    Raction_unbind("settings.save");
    Raction_unbind("settings.download_asr");
    Raction_unbind("settings.download_melo");
    Raction_unbind("settings.download_wake");
    Raction_unbind("settings.record_trigger");
    Raction_unbind("settings.record_revision");
    Raction_unbind("settings.record_screenshot");
    Raction_unbind("settings.fetch_models");
    Raction_unbind("settings.fetch_asr_models");
    Raction_unbind("settings.reset_token_stats");
    Raction_unbind("settings.reset_llm_prompts");
    Raction_unbind("settings.prompt_tab_system");
    Raction_unbind("settings.prompt_tab_user");
    Raction_unbind("settings.prompt_tab_hotwords");
    Raction_unbind("settings.prompt_tab_regex");
    Raction_unbind("settings.speech_tab_asr");
    Raction_unbind("settings.speech_tab_tts");
    Raction_unbind("settings.speech_tab_wake");
    Raction_unbind("settings.desktop_tab_hotkeys");
    Raction_unbind("settings.desktop_tab_input");
    Raction_unbind("settings.desktop_tab_post");
    Raction_unbind("settings.reset_hotkeys");
    Raction_unbind("settings.add_mcp_server");
    Raction_unbind("settings.reset_ui_scale");
}

void SettingsPage::buildUi()
{
    m_root = loadXmlWidget("ui/settings_page.xml");
    if (m_root == R_INVALID_ID) {
        m_root = Rwidget_create(R_WIDGET_VBOX);
        return;
    }

    m_statusLabel = Rwidget_find(m_root, "settingsStatusLabel");
    m_mutedLabels.push_back(m_statusLabel);
    m_switcher = Rwidget_find(m_root, "settingsSwitcher");
    if (m_switcher != R_INVALID_ID) {
        static constexpr std::array<const char *, 6> kSubPages = {
            "ui/settings/llm.xml",     "ui/settings/mcp.xml",
            "ui/settings/speech.xml",  "ui/settings/desktop_input.xml",
            "ui/settings/general.xml", "ui/settings/about.xml",
        };
        for (const char *subPath : kSubPages) {
            Rid page = loadXmlWidget(subPath);
            if (page == R_INVALID_ID) {
                page = Rwidget_create(R_WIDGET_VBOX);
            }
            Rwidget_add_child(m_switcher, page);
        }
    }

    for (const char *cardName :
         {"settingsHeaderBorder", "llmCard", "mcpCard", "speechCard",
          "desktopCard", "themeCard", "behaviorCard", "aboutCard"})
    {
        if (Rid card = Rwidget_find(m_root, cardName); card != R_INVALID_ID) {
            m_sectionCards.push_back(card);
        }
    }
    if (Rid captureHint = Rwidget_find(m_root, "captureHintLabel");
        captureHint != R_INVALID_ID)
    {
        m_mutedLabels.push_back(captureHint);
    }
    if (Rid regexHint = Rwidget_find(m_root, "regexHintLabel");
        regexHint != R_INVALID_ID)
    {
        m_mutedLabels.push_back(regexHint);
    }
    selectCategory(0);

    m_themeCombo = Rwidget_find(m_root, "themeCombo");
    for (const auto &preset : themePresets()) {
        Rcombo_box_add_item(m_themeCombo, preset.label);
    }
    Rcombo_box_set_selected(m_themeCombo, m_themeIndex);
    Rcombo_box_set_changed_callback(
        m_themeCombo,
        [](Rid, int index, void *userData) {
            static_cast<SettingsPage *>(userData)->onThemeSelected(index);
        },
        this);

    m_languageCombo = Rwidget_find(m_root, "languageCombo");
    populateLanguageCombo();
    Rcombo_box_set_changed_callback(
        m_languageCombo,
        [](Rid, int index, void *userData) {
            static_cast<SettingsPage *>(userData)->onLanguageSelected(index);
        },
        this);

    m_modeCombo = Rwidget_find(m_root, "modeCombo");
    populateModeCombo();

    m_triggerHotkeyInput = Rwidget_find(m_root, "triggerHotkeyInput");
    m_recordTriggerBtn = Rwidget_find(m_root, "recordTriggerBtn");
    m_revisionHotkeyInput = Rwidget_find(m_root, "revisionHotkeyInput");
    m_recordRevisionBtn = Rwidget_find(m_root, "recordRevisionBtn");
    m_screenshotHotkeyInput = Rwidget_find(m_root, "screenshotHotkeyInput");
    m_recordScreenshotBtn = Rwidget_find(m_root, "recordScreenshotBtn");

    m_keywordsEnabledCheck = Rwidget_find(m_root, "keywordsEnabledCheck");
    m_stopAsrKeywordInput = Rwidget_find(m_root, "stopAsrKeywordInput");
    m_stopLlmKeywordInput = Rwidget_find(m_root, "stopLlmKeywordInput");
    m_stopOcrLlmKeywordInput = Rwidget_find(m_root, "stopOcrLlmKeywordInput");
    m_sendKeywordInput = Rwidget_find(m_root, "sendKeywordInput");
    m_wakeWordEnabledCheck = Rwidget_find(m_root, "wakeWordEnabledCheck");
    m_wakeLangCombo = Rwidget_find(m_root, "wakeLangCombo");
    Rcombo_box_set_changed_callback(
        m_wakeLangCombo,
        [](Rid, int, void *userData) {
            static_cast<SettingsPage *>(userData)->updateModelInstallStatus();
        },
        this);
    m_wakeWordInput = Rwidget_find(m_root, "wakeWordInput");
    m_wakeModelStatus = Rwidget_find(m_root, "wakeModelStatus");
    m_downloadWakeModelBtn = Rwidget_find(m_root, "downloadWakeModelBtn");
    m_regexEditor = Rwidget_find(m_root, "regexEditor");

    m_providerCombo = Rwidget_find(m_root, "providerCombo");
    Rcombo_box_set_changed_callback(
        m_providerCombo,
        [](Rid, int index, void *userData) {
            static_cast<SettingsPage *>(userData)->onProviderSelected(index);
        },
        this);
    m_apiFormatCombo = Rwidget_find(m_root, "apiFormatCombo");
    populateApiFormatCombo();
    m_modelCombo = Rwidget_find(m_root, "modelCombo");
    m_fetchModelsBtn = Rwidget_find(m_root, "fetchModelsBtn");
    m_endpointInput = Rwidget_find(m_root, "endpointInput");
    m_apiKeyInput = Rwidget_find(m_root, "apiKeyInput");
    m_llmSystemPromptEditor = Rwidget_find(m_root, "llmSystemPromptEditor");
    m_llmUserPromptEditor = Rwidget_find(m_root, "llmUserPromptEditor");
    m_promptTabBar = Rwidget_find(m_root, "promptTabBar");
    m_promptTabSystemBtn = Rwidget_find(m_root, "promptTabSystemBtn");
    m_promptTabUserBtn = Rwidget_find(m_root, "promptTabUserBtn");
    m_promptTabHotwordsBtn = Rwidget_find(m_root, "promptTabHotwordsBtn");
    m_promptTabRegexBtn = Rwidget_find(m_root, "promptTabRegexBtn");
    m_promptResetBtn = Rwidget_find(m_root, "promptResetBtn");
    m_addMcpServerBtn = Rwidget_find(m_root, "addMcpServerBtn");
    m_promptSwitcher = Rwidget_find(m_root, "promptSwitcher");
    selectPromptTab(0);

    m_speechTabBar = Rwidget_find(m_root, "speechTabBar");
    m_speechTabAsrBtn = Rwidget_find(m_root, "speechTabAsrBtn");
    m_speechTabTtsBtn = Rwidget_find(m_root, "speechTabTtsBtn");
    m_speechTabWakeBtn = Rwidget_find(m_root, "speechTabWakeBtn");
    m_speechSwitcher = Rwidget_find(m_root, "speechSwitcher");
    selectSpeechTab(0);

    m_desktopTabBar = Rwidget_find(m_root, "desktopTabBar");
    m_desktopTabHotkeysBtn = Rwidget_find(m_root, "desktopTabHotkeysBtn");
    m_desktopTabInputBtn = Rwidget_find(m_root, "desktopTabInputBtn");
    m_desktopTabPostBtn = Rwidget_find(m_root, "desktopTabPostBtn");
    m_desktopSwitcher = Rwidget_find(m_root, "desktopSwitcher");
    m_resetHotkeysBtn = Rwidget_find(m_root, "resetHotkeysBtn");
    selectDesktopTab(0);
    m_llmHistoryRoundsInput = Rwidget_find(m_root, "llmHistoryRoundsInput");
    m_assistantMaxIterationsInput =
        Rwidget_find(m_root, "assistantMaxIterationsInput");
    m_assistantZennyToolsCheck =
        Rwidget_find(m_root, "assistantZennyToolsCheck");
    m_assistantShellToolCheck = Rwidget_find(m_root, "assistantShellToolCheck");
    m_assistantShellConfirmCheck =
        Rwidget_find(m_root, "assistantShellConfirmCheck");
    m_mcpServersEditor = Rwidget_find(m_root, "mcpServersEditor");
    m_tokenStatsLabel = Rwidget_find(m_root, "tokenStatsLabel");
    m_mutedLabels.push_back(m_tokenStatsLabel);

    m_asrCombo = Rwidget_find(m_root, "asrCombo");
    Rcombo_box_set_changed_callback(
        m_asrCombo,
        [](Rid, int, void *userData) {
            auto *page = static_cast<SettingsPage *>(userData);
            page->refreshAsrOnlineFields();
            page->updateModelInstallStatus();
        },
        this);
    m_asrInstallRow = Rwidget_find(m_root, "asrInstallRow");
    m_asrInstallStatus = Rwidget_find(m_root, "asrInstallStatus");
    m_mutedLabels.push_back(m_asrInstallStatus);
    m_downloadAsrBtn = Rwidget_find(m_root, "downloadAsrBtn");
    m_asrEndpointRow = Rwidget_find(m_root, "asrEndpointRow");
    m_asrApiKeyRow = Rwidget_find(m_root, "asrApiKeyRow");
    m_asrModelRow = Rwidget_find(m_root, "asrModelRow");
    m_asrEndpointInput = Rwidget_find(m_root, "asrEndpointInput");
    m_asrApiKeyInput = Rwidget_find(m_root, "asrApiKeyInput");
    m_asrModelCombo = Rwidget_find(m_root, "asrModelCombo");
    m_fetchAsrModelsBtn = Rwidget_find(m_root, "fetchAsrModelsBtn");
    m_hotwordsEditor = Rwidget_find(m_root, "hotwordsEditor");

    m_ttsProviderCombo = Rwidget_find(m_root, "ttsProviderCombo");
    populateTtsProviderCombo();
    m_ttsEdgeVoiceCombo = Rwidget_find(m_root, "ttsEdgeVoiceCombo");
    populateEdgeVoiceCombo();
    m_ttsMeloStatus = Rwidget_find(m_root, "ttsMeloStatus");
    m_mutedLabels.push_back(m_ttsMeloStatus);
    m_downloadMeloBtn = Rwidget_find(m_root, "downloadMeloBtn");

    m_uiScaleSlider = Rwidget_find(m_root, "uiScaleSlider");
    m_uiScaleValueLabel = Rwidget_find(m_root, "uiScaleValueLabel");
    m_uiScaleHintLabel = Rwidget_find(m_root, "uiScaleHintLabel");
    if (m_uiScaleHintLabel != R_INVALID_ID) {
        m_mutedLabels.push_back(m_uiScaleHintLabel);
    }
    if (m_uiScaleSlider != R_INVALID_ID) {
        Rslider_set_value(m_uiScaleSlider, m_uiScale);
        updateUiScaleLabel(m_uiScale);
        Rslider_set_changed_callback(
            m_uiScaleSlider,
            [](Rid, float value, void *userData) {
                auto *page = static_cast<SettingsPage *>(userData);
                if (page->m_suppressUiScaleCallback) {
                    return;
                }
                const float clamped = clampUiScale(value);
                page->m_uiScale = clamped;
                page->updateUiScaleLabel(clamped);
                if (page->m_onUiScaleChanged) {
                    page->m_onUiScaleChanged(clamped);
                }
            },
            this);
    }

    m_opacitySlider = Rwidget_find(m_root, "opacitySlider");
    Rslider_set_changed_callback(
        m_opacitySlider,
        [](Rid, float value, void *userData) {
            static_cast<SettingsPage *>(userData)->updateOpacityLabel(value);
        },
        this);
    m_opacityValueLabel = Rwidget_find(m_root, "opacityValueLabel");
    m_pasteDelayInput = Rwidget_find(m_root, "pasteDelayInput");
    m_useClipboardCheck = Rwidget_find(m_root, "useClipboardCheck");
    m_copyClipboardCheck = Rwidget_find(m_root, "copyClipboardCheck");
    m_restoreClipboardCheck = Rwidget_find(m_root, "restoreClipboardCheck");
    m_preferAccessibilityCheck =
        Rwidget_find(m_root, "preferAccessibilityCheck");
    m_ocrEnglishOnlyCheck = Rwidget_find(m_root, "ocrEnglishOnlyCheck");
    m_startMinimizedCheck = Rwidget_find(m_root, "startMinimizedCheck");

    m_screenshotFormatCombo = Rwidget_find(m_root, "screenshotFormatCombo");
    populateCaptureCombos();

    if (Rid verLabel = Rwidget_find(m_root, "aboutVersionLabel");
        verLabel != R_INVALID_ID)
    {
        Rlabel_set_text(verLabel, "v" ZENNY_GUI_VERSION);
    }
    if (Rid fwLabel = Rwidget_find(m_root, "aboutFrameworkLabel");
        fwLabel != R_INVALID_ID)
    {
        Rlabel_set_text(fwLabel, "Raven " RAVEN_API_VERSION " (Apache-2.0)");
    }

    Raction_bind(
        "settings.reload",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->loadFromStore();
        },
        this);
    Raction_bind(
        "settings.save",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->saveSettings();
        },
        this);
    Raction_bind(
        "settings.download_asr",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->startAsrDownload();
        },
        this);
    Raction_bind(
        "settings.download_melo",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->startMeloDownload();
        },
        this);
    Raction_bind(
        "settings.download_wake",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->startWakeDownload();
        },
        this);
    Raction_bind(
        "settings.reset_token_stats",
        [](Rid, const char *, void *userData) {
            core::resetLlmTokenStats();
            static_cast<SettingsPage *>(userData)->updateTokenStatsLabel();
        },
        this);
    Raction_bind(
        "settings.reset_llm_prompts",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->resetLlmPrompts();
        },
        this);
    Raction_bind(
        "settings.prompt_tab_system",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->selectPromptTab(0);
        },
        this);
    Raction_bind(
        "settings.prompt_tab_user",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->selectPromptTab(1);
        },
        this);
    Raction_bind(
        "settings.prompt_tab_hotwords",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->selectPromptTab(2);
        },
        this);
    Raction_bind(
        "settings.prompt_tab_regex",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->selectPromptTab(3);
        },
        this);
    Raction_bind(
        "settings.speech_tab_asr",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->selectSpeechTab(0);
        },
        this);
    Raction_bind(
        "settings.speech_tab_tts",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->selectSpeechTab(1);
        },
        this);
    Raction_bind(
        "settings.speech_tab_wake",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->selectSpeechTab(2);
        },
        this);
    Raction_bind(
        "settings.desktop_tab_hotkeys",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->selectDesktopTab(0);
        },
        this);
    Raction_bind(
        "settings.desktop_tab_input",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->selectDesktopTab(1);
        },
        this);
    Raction_bind(
        "settings.desktop_tab_post",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->selectDesktopTab(2);
        },
        this);
    Raction_bind(
        "settings.reset_hotkeys",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->resetHotkeys();
        },
        this);
    Raction_bind(
        "settings.add_mcp_server",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->openAddMcpServerDialog();
        },
        this);
    Raction_bind(
        "settings.reset_ui_scale",
        [](Rid, const char *, void *userData) {
            auto *page = static_cast<SettingsPage *>(userData);
            page->setUiScaleValue(1.0f);
            if (page->m_onUiScaleChanged) {
                page->m_onUiScaleChanged(1.0f);
            }
        },
        this);
    Raction_bind(
        "settings.record_trigger",
        [](Rid, const char *, void *userData) {
            auto *self = static_cast<SettingsPage *>(userData);
            self->startHotkeyRecord(self->m_triggerHotkeyInput,
                                    self->m_recordTriggerBtn);
        },
        this);
    Raction_bind(
        "settings.record_revision",
        [](Rid, const char *, void *userData) {
            auto *self = static_cast<SettingsPage *>(userData);
            self->startHotkeyRecord(self->m_revisionHotkeyInput,
                                    self->m_recordRevisionBtn);
        },
        this);
    Raction_bind(
        "settings.record_screenshot",
        [](Rid, const char *, void *userData) {
            auto *self = static_cast<SettingsPage *>(userData);
            self->startHotkeyRecord(self->m_screenshotHotkeyInput,
                                    self->m_recordScreenshotBtn);
        },
        this);
    Raction_bind(
        "settings.fetch_models",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->fetchModels();
        },
        this);
    Raction_bind(
        "settings.fetch_asr_models",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->fetchAsrModels();
        },
        this);

    refreshTheme();
}

void SettingsPage::setUiScaleCallback(std::function<void(float)> callback)
{
    m_onUiScaleChanged = std::move(callback);
}

void SettingsPage::setUiScaleValue(float scale)
{
    const float clamped = clampUiScale(scale);
    m_uiScale = clamped;
    m_suppressUiScaleCallback = true;
    if (m_uiScaleSlider != R_INVALID_ID) {
        Rslider_set_value(m_uiScaleSlider, clamped);
    }
    m_suppressUiScaleCallback = false;
    updateUiScaleLabel(clamped);
}

void SettingsPage::updateUiScaleLabel(float value)
{
    if (m_uiScaleValueLabel == R_INVALID_ID) {
        return;
    }
    const int percent =
        static_cast<int>(std::lround(clampUiScale(value) * 100.0f));
    const std::string text = std::to_string(percent) + "%";
    Rlabel_set_text(m_uiScaleValueLabel, text.c_str());
}

void SettingsPage::updateOpacityLabel(float value)
{
    const int percent = static_cast<int>(std::lround(value * 100.0f));
    Rlabel_set_text(m_opacityValueLabel,
                    (std::to_string(percent) + "%").c_str());
}

void SettingsPage::loadFromStore()
{
    if (!m_configStore) {
        return;
    }

    const auto doc = m_configStore->document();
    const auto settings = doc.value("settings", nlohmann::json::object());

    const auto language = settings.value("language", std::string{"system"});
    int langIndex = 0;
    for (int i = 0; i < static_cast<int>(kLanguageIds.size()); ++i) {
        if (language == kLanguageIds[i]) {
            langIndex = i;
            break;
        }
    }
    Rcombo_box_set_selected(m_languageCombo, langIndex);

    const auto activeMode =
        settings.value("activeMode", std::string{"asr_only"});
    int modeIndex = 0;
    for (int i = 0; i < static_cast<int>(kModeIds.size()); ++i) {
        if (activeMode == kModeIds[i]) {
            modeIndex = i;
            break;
        }
    }
    Rcombo_box_set_selected(m_modeCombo, modeIndex);

    Rtext_input_set_text(
        m_triggerHotkeyInput,
        settings.value("triggerHotkey", std::string{}).c_str());
    Rtext_input_set_text(
        m_revisionHotkeyInput,
        settings.value("revisionHotkey", std::string{}).c_str());
    Rtext_input_set_text(
        m_screenshotHotkeyInput,
        settings.value("screenshotHotkey", std::string{}).c_str());

    Rcheckbox_set_checked(
        m_keywordsEnabledCheck,
        settings.value("voiceControlKeywordsEnabled", true) ? R_TRUE : R_FALSE);
    Rtext_input_set_text(
        m_stopAsrKeywordInput,
        settings.value("voiceStopAsrKeyword", std::string{"结束录音"}).c_str());
    Rtext_input_set_text(
        m_stopLlmKeywordInput,
        settings.value("voiceStopLlmKeyword", std::string{"结束录音并整理"})
            .c_str());
    Rtext_input_set_text(
        m_stopOcrLlmKeywordInput,
        settings.value("voiceStopOcrLlmKeyword", std::string{"结束录音并修复"})
            .c_str());
    Rtext_input_set_text(
        m_sendKeywordInput,
        settings.value("voiceSendKeyword", std::string{"发送出去"}).c_str());

    Rcheckbox_set_checked(m_wakeWordEnabledCheck,
                          settings.value("wakeWordEnabled", false) ? R_TRUE
                                                                   : R_FALSE);
    Rcombo_box_clear_items(m_wakeLangCombo);
    Rcombo_box_add_item(m_wakeLangCombo, Rtr("settings.keywords.wake_lang_zh"));
    Rcombo_box_add_item(m_wakeLangCombo, Rtr("settings.keywords.wake_lang_en"));
    const auto wakeLang = settings.value("wakeWordLanguage", std::string{"zh"});
    Rcombo_box_set_selected(m_wakeLangCombo, wakeLang == "en" ? 1 : 0);
    Rtext_input_set_text(
        m_wakeWordInput,
        settings.value("wakeWord", std::string{"开始录音"}).c_str());

    std::string regexText;
    if (settings.contains("regexReplacements") &&
        settings.at("regexReplacements").is_array())
    {
        for (const auto &rule : settings.at("regexReplacements")) {
            if (!rule.is_object()) {
                continue;
            }
            const auto pat = rule.value("pattern", std::string{});
            if (pat.empty()) {
                continue;
            }
            const auto rep = rule.value("replacement", std::string{});
            if (!regexText.empty()) {
                regexText += '\n';
            }
            regexText += pat + " => " + rep;
        }
    }
    Rtext_editor_set_text(m_regexEditor, regexText.c_str());

    // Populate LLM providers
    m_providerIds.clear();
    Rcombo_box_clear_items(m_providerCombo);
    const auto presets = doc.value("llmPresets", nlohmann::json::object());
    const auto currentProvider = settings.value("llmProviderId", std::string{});
    int selectedProvider = 0;
    if (presets.is_object()) {
        for (const auto &[id, item] : presets.items()) {
            const std::string display =
                item.is_object() ? item.value("name", id) : id;
            if (id == currentProvider) {
                selectedProvider = static_cast<int>(m_providerIds.size());
            }
            m_providerIds.push_back(id);
            Rcombo_box_add_item(m_providerCombo, display.c_str());
        }
    }
    if (!m_providerIds.empty()) {
        Rcombo_box_set_selected(m_providerCombo, selectedProvider);
        onProviderSelected(selectedProvider);
    }

    Rtext_editor_set_text(
        m_llmSystemPromptEditor,
        settings.value("llmSystemPrompt", std::string{}).c_str());
    Rtext_editor_set_text(
        m_llmUserPromptEditor,
        settings.value("llmUserPrompt", std::string{}).c_str());
    if (m_llmHistoryRoundsInput != R_INVALID_ID) {
        Rtext_input_set_text(
            m_llmHistoryRoundsInput,
            std::to_string(settings.value("llmHistoryRounds", 20)).c_str());
    }
    if (m_assistantMaxIterationsInput != R_INVALID_ID) {
        Rtext_input_set_text(
            m_assistantMaxIterationsInput,
            std::to_string(settings.value("assistantMaxIterations", 50))
                .c_str());
    }
    if (m_assistantZennyToolsCheck != R_INVALID_ID) {
        Rcheckbox_set_checked(
            m_assistantZennyToolsCheck,
            settings.value("assistantZennyTools", true) ? R_TRUE : R_FALSE);
    }
    if (m_assistantShellToolCheck != R_INVALID_ID) {
        Rcheckbox_set_checked(
            m_assistantShellToolCheck,
            settings.value("assistantShellTool", false) ? R_TRUE : R_FALSE);
    }
    if (m_assistantShellConfirmCheck != R_INVALID_ID) {
        Rcheckbox_set_checked(m_assistantShellConfirmCheck,
                              settings.value("assistantShellApproval",
                                             std::string{"ask"}) != "always"
                                  ? R_TRUE
                                  : R_FALSE);
    }
    if (m_mcpServersEditor != R_INVALID_ID) {
        const auto mcpServers =
            settings.value("mcpServers", nlohmann::json::array());
        Rtext_editor_set_text(m_mcpServersEditor, mcpServers.dump(2).c_str());
    }
    updateTokenStatsLabel();

    // Populate ASR models
    m_asrIds.clear();
    Rcombo_box_clear_items(m_asrCombo);
    const auto asrPresets = doc.value("asrPresets", nlohmann::json::object());
    const auto currentAsr = settings.value("asrProviderId", std::string{});
    int selectedAsr = 0;
    if (asrPresets.is_object()) {
        for (const auto &[id, item] : asrPresets.items()) {
            std::string display = id;
            if (item.is_object()) {
                display = item.value("name", id);
                const auto langs = item.value("languages", std::string{});
                if (!langs.empty()) {
                    display += " (" + langs + ")";
                }
            }
            if (id == currentAsr) {
                selectedAsr = static_cast<int>(m_asrIds.size());
            }
            m_asrIds.push_back(id);
            Rcombo_box_add_item(m_asrCombo, display.c_str());
        }
    }
    if (!m_asrIds.empty()) {
        Rcombo_box_set_selected(m_asrCombo, selectedAsr);
    }
    refreshAsrOnlineFields();

    std::string hotwordsText;
    if (settings.contains("hotwords") && settings.at("hotwords").is_array()) {
        for (const auto &hw : settings.at("hotwords")) {
            if (hw.is_string() && !hw.get_ref<const std::string &>().empty()) {
                if (!hotwordsText.empty()) {
                    hotwordsText += ' ';
                }
                hotwordsText += hw.get_ref<const std::string &>();
            }
        }
    }
    Rtext_editor_set_text(m_hotwordsEditor, hotwordsText.c_str());

    // TTS settings
    const auto ttsProvider = settings.value("ttsProvider", std::string{"edge"});
    int ttsIdx = 0;
    for (int i = 0; i < static_cast<int>(kTtsProviderIds.size()); ++i) {
        if (ttsProvider == kTtsProviderIds[static_cast<size_t>(i)]) {
            ttsIdx = i;
            break;
        }
    }
    Rcombo_box_set_selected(m_ttsProviderCombo, ttsIdx);
    Rcombo_box_set_text(
        m_ttsEdgeVoiceCombo,
        settings.value("ttsEdgeVoice", std::string{"zh-CN-XiaoxiaoNeural"})
            .c_str());

    const float opacity = std::clamp(
        static_cast<float>(settings.value("overlayOpacity", 0.8)), 0.2f, 1.0f);
    Rslider_set_value(m_opacitySlider, opacity);
    updateOpacityLabel(opacity);

    Rtext_input_set_text(
        m_pasteDelayInput,
        std::to_string(settings.value("pasteDelayMs", 200)).c_str());

    Rcheckbox_set_checked(m_useClipboardCheck,
                          settings.value("useClipboard", false) ? R_TRUE
                                                                : R_FALSE);
    Rcheckbox_set_checked(m_copyClipboardCheck,
                          settings.value("copyToClipboard", false) ? R_TRUE
                                                                   : R_FALSE);
    Rcheckbox_set_checked(m_restoreClipboardCheck,
                          settings.value("restoreClipboard", true) ? R_TRUE
                                                                   : R_FALSE);
    Rcheckbox_set_checked(
        m_preferAccessibilityCheck,
        settings.value("preferAccessibilityOverOcr", true) ? R_TRUE : R_FALSE);
    Rcheckbox_set_checked(
        m_ocrEnglishOnlyCheck,
        settings.value("ocrEnglishWordsOnly", false) ? R_TRUE : R_FALSE);
    Rcheckbox_set_checked(m_startMinimizedCheck,
                          settings.value("startMinimized", false) ? R_TRUE
                                                                  : R_FALSE);

    const auto screenshotFormat =
        settings.value("screenshotFormat", std::string{"webp"});
    int screenshotFormatIdx = 0;
    for (int i = 0; i < static_cast<int>(kScreenshotFormatIds.size()); ++i) {
        if (screenshotFormat == kScreenshotFormatIds[static_cast<size_t>(i)]) {
            screenshotFormatIdx = i;
            break;
        }
    }
    Rcombo_box_set_selected(m_screenshotFormatCombo, screenshotFormatIdx);

    Rlabel_set_text(m_statusLabel, "");
    updateModelInstallStatus();
}

void SettingsPage::onProviderSelected(int index)
{
    if (!m_configStore || index < 0 ||
        index >= static_cast<int>(m_providerIds.size()))
    {
        return;
    }
    const auto doc = m_configStore->document();
    const auto presets = doc.value("llmPresets", nlohmann::json::object());
    const auto &id = m_providerIds[static_cast<size_t>(index)];
    if (!presets.contains(id) || !presets.at(id).is_object()) {
        return;
    }
    const auto &provider = presets.at(id);
    Rcombo_box_clear_items(m_modelCombo);
    const auto currentModel = provider.value("currentModel", std::string{});
    if (provider.contains("models") && provider.at("models").is_object()) {
        for (const auto &[modelKey, modelVal] : provider.at("models").items()) {
            const std::string name = modelVal.is_object()
                                         ? modelVal.value("name", modelKey)
                                         : modelKey;
            Rcombo_box_add_item(m_modelCombo, name.c_str());
        }
    }
    Rcombo_box_set_text(m_modelCombo, currentModel.c_str());
    const std::string endpoint = provider.value("endpoint", std::string{});
    std::string apiFormat = provider.value("apiFormat", std::string{});
    if (apiFormat.empty()) {
        apiFormat = endpoint.find("generativelanguage.googleapis.com") !=
                            std::string::npos
                        ? "gemini"
                        : "openai";
    }
    if (m_apiFormatCombo != R_INVALID_ID) {
        Rcombo_box_set_selected(m_apiFormatCombo,
                                apiFormat == "gemini" ? 1 : 0);
        Rwidget_set_enabled(m_apiFormatCombo,
                            id == "custom" ? R_TRUE : R_FALSE);
    }
    Rtext_input_set_text(m_endpointInput, endpoint.c_str());
    Rtext_input_set_text(m_apiKeyInput,
                         provider.value("apiKey", std::string{}).c_str());
}

void SettingsPage::selectPromptTab(int index)
{
    m_promptTabIndex = std::clamp(index, 0, 3);
    if (m_promptSwitcher != R_INVALID_ID) {
        Rswitcher_set_index(m_promptSwitcher, m_promptTabIndex);
    }
    const bool isPrompt = (m_promptTabIndex == 0 || m_promptTabIndex == 1);
    if (m_promptResetBtn != R_INVALID_ID) {
        Rwidget_set_visibility(m_promptResetBtn,
                               isPrompt ? R_VISIBLE : R_COLLAPSED);
    }
    stylePromptTabs();
}

void SettingsPage::selectSpeechTab(int index)
{
    m_speechTabIndex = std::clamp(index, 0, 2);
    if (m_speechSwitcher != R_INVALID_ID) {
        Rswitcher_set_index(m_speechSwitcher, m_speechTabIndex);
    }
    styleSpeechTabs();
}

void SettingsPage::selectDesktopTab(int index)
{
    m_desktopTabIndex = std::clamp(index, 0, 2);
    if (m_desktopSwitcher != R_INVALID_ID) {
        Rswitcher_set_index(m_desktopSwitcher, m_desktopTabIndex);
    }
    if (m_resetHotkeysBtn != R_INVALID_ID) {
        Rwidget_set_visibility(m_resetHotkeysBtn, m_desktopTabIndex == 0
                                                      ? R_VISIBLE
                                                      : R_COLLAPSED);
    }
    styleDesktopTabs();
}

void SettingsPage::styleSegmentedTabBar(Rid bar,
                                        const std::vector<Rid> &buttons,
                                        int activeIndex)
{
    if (bar != R_INVALID_ID) {
        float tr = 0.5f, tg = 0.5f, tb = 0.5f, ta = 1.0f;
        Rtheme_get_color(R_COLOR_TEXT, &tr, &tg, &tb, &ta);
        Rborder_set_material(bar, R_MATERIAL_SOLID);
        Rborder_set_background(bar, tr, tg, tb, 0.08f);
        Rborder_set_outline(bar, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    }
    float ir = 1.0f, ig = 1.0f, ib = 1.0f, ia = 1.0f;
    Rtheme_get_color(R_COLOR_INPUT, &ir, &ig, &ib, &ia);
    float tr = 0.2f, tg = 0.2f, tb = 0.2f, ta = 1.0f;
    Rtheme_get_color(R_COLOR_TEXT, &tr, &tg, &tb, &ta);
    for (int i = 0; i < static_cast<int>(buttons.size()); ++i) {
        const Rid btn = buttons[static_cast<std::size_t>(i)];
        if (btn == R_INVALID_ID) {
            continue;
        }
        Rwidget_set_metric(btn, R_METRIC_CORNER_RADIUS, 11.0f);
        Rwidget_set_metric(btn, R_METRIC_PADDING_X, 12.0f);
        Rwidget_set_metric(btn, R_METRIC_PADDING_Y, 4.0f);
        Rwidget_set_metric(btn, R_METRIC_BORDER_WIDTH, 0.0f);
        if (i == activeIndex) {
            Rbutton_set_style(btn, R_BUTTON_DEFAULT);
            Rwidget_set_color(btn, R_COLOR_CONTROL, ir, ig, ib, 0.98f);
            Rwidget_set_color(btn, R_COLOR_CONTROL_HOVERED, ir, ig, ib, 0.98f);
            Rwidget_set_color(btn, R_COLOR_CONTROL_BORDER, 0.0f, 0.0f, 0.0f,
                              0.0f);
            Rwidget_set_color(btn, R_COLOR_TEXT, tr, tg, tb, 1.0f);
        }
        else {
            Rbutton_set_style(btn, R_BUTTON_FLAT);
            Rwidget_set_color(btn, R_COLOR_CONTROL, 0.0f, 0.0f, 0.0f, 0.0f);
            Rwidget_set_color(btn, R_COLOR_CONTROL_HOVERED, tr, tg, tb, 0.06f);
            Rwidget_set_color(btn, R_COLOR_TEXT, tr, tg, tb, ta * 0.7f);
        }
    }
}

void SettingsPage::stylePromptTabs()
{
    styleSegmentedTabBar(m_promptTabBar,
                         {m_promptTabSystemBtn, m_promptTabUserBtn,
                          m_promptTabHotwordsBtn, m_promptTabRegexBtn},
                         m_promptTabIndex);
}

void SettingsPage::styleSpeechTabs()
{
    styleSegmentedTabBar(
        m_speechTabBar,
        {m_speechTabAsrBtn, m_speechTabTtsBtn, m_speechTabWakeBtn},
        m_speechTabIndex);
}

void SettingsPage::styleDesktopTabs()
{
    styleSegmentedTabBar(
        m_desktopTabBar,
        {m_desktopTabHotkeysBtn, m_desktopTabInputBtn, m_desktopTabPostBtn},
        m_desktopTabIndex);
}

void SettingsPage::resetLlmPrompts()
{
    if (!m_configStore || m_llmSystemPromptEditor == R_INVALID_ID ||
        m_llmUserPromptEditor == R_INVALID_ID)
    {
        return;
    }
    const auto defaults = m_configStore->defaults();
    const auto settings = defaults.value("settings", nlohmann::json::object());
    const auto systemPrompt = settings.value("llmSystemPrompt", std::string{});
    const auto userPrompt = settings.value("llmUserPrompt", std::string{});
    Rtext_editor_set_text(m_llmSystemPromptEditor, systemPrompt.c_str());
    Rtext_editor_set_text(m_llmUserPromptEditor, userPrompt.c_str());
    Rlabel_set_text(m_statusLabel, Rtr("settings.llm.prompts_reset"));
}

void SettingsPage::resetHotkeys()
{
    if (!m_configStore) {
        return;
    }
    stopHotkeyRecord();
    const auto defaults = m_configStore->defaults();
    const auto settings = defaults.value("settings", nlohmann::json::object());
    const auto applyDefault = [&](Rid input, const char *key) {
        if (input != R_INVALID_ID) {
            const auto value = settings.value(key, std::string{});
            Rtext_input_set_text(input, value.c_str());
        }
    };
    applyDefault(m_triggerHotkeyInput, "triggerHotkey");
    applyDefault(m_revisionHotkeyInput, "revisionHotkey");
    applyDefault(m_screenshotHotkeyInput, "screenshotHotkey");
    Rlabel_set_text(m_statusLabel, Rtr("settings.mode.hotkeys_reset"));
}

namespace
{
std::string mcpTrimCopy(const std::string &value)
{
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

std::vector<std::string> parseMcpArgs(const std::string &input)
{
    std::vector<std::string> args;
    std::string current;
    char quote = '\0';
    bool inToken = false;
    for (std::size_t i = 0; i < input.size(); ++i) {
        const char ch = input[i];
        if (quote != '\0') {
            if (ch == quote) {
                quote = '\0';
            }
            else if (ch == '\\' && quote == '"' && i + 1 < input.size() &&
                     (input[i + 1] == '"' || input[i + 1] == '\\'))
            {
                current.push_back(input[++i]);
            }
            else {
                current.push_back(ch);
            }
            continue;
        }
        if (ch == '"' || ch == '\'') {
            quote = ch;
            inToken = true;
            continue;
        }
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            if (inToken) {
                args.push_back(std::move(current));
                current.clear();
                inToken = false;
            }
            continue;
        }
        current.push_back(ch);
        inToken = true;
    }
    if (inToken) {
        args.push_back(std::move(current));
    }
    return args;
}

bool parseMcpKeyValues(const std::string &input, char primarySep,
                       char secondarySep, nlohmann::json &outObject,
                       std::string &errorLine)
{
    outObject = nlohmann::json::object();
    std::size_t pos = 0;
    while (pos <= input.size()) {
        std::size_t end = input.find('\n', pos);
        if (end == std::string::npos) {
            end = input.size();
        }
        std::string line = mcpTrimCopy(input.substr(pos, end - pos));
        if (!line.empty()) {
            std::size_t sep = line.find(primarySep);
            if (sep == std::string::npos && secondarySep != '\0') {
                sep = line.find(secondarySep);
            }
            if (sep == std::string::npos) {
                errorLine = std::move(line);
                return false;
            }
            const std::string key = mcpTrimCopy(line.substr(0, sep));
            const std::string val = mcpTrimCopy(line.substr(sep + 1));
            if (key.empty()) {
                errorLine = std::move(line);
                return false;
            }
            outObject[key] = val;
        }
        if (end == input.size()) {
            break;
        }
        pos = end + 1;
    }
    return true;
}
} // namespace

void SettingsPage::openAddMcpServerDialog()
{
    if (m_mcpServersEditor == R_INVALID_ID) {
        return;
    }
    const Rid window = Rwidget_get_window(m_root);
    if (window == R_INVALID_ID) {
        return;
    }

    nlohmann::json existing = nlohmann::json::array();
    const char *rawExisting = Rtext_editor_get_text(m_mcpServersEditor);
    const std::string existingText = rawExisting ? rawExisting : "";
    if (existingText.find_first_not_of(" \t\r\n") != std::string::npos) {
        try {
            existing = nlohmann::json::parse(existingText);
            if (!existing.is_array()) {
                Rlabel_set_text(m_statusLabel,
                                Rtr("settings.llm.mcp_dialog.err_existing"));
                return;
            }
        }
        catch (const std::exception &) {
            Rlabel_set_text(m_statusLabel,
                            Rtr("settings.llm.mcp_dialog.err_existing"));
            return;
        }
    }
    if (existing.size() >= 32) {
        Rlabel_set_text(m_statusLabel,
                        Rtr("settings.llm.mcp_dialog.err_limit"));
        return;
    }

    struct McpDialogState
    {
        const nlohmann::json *existing = nullptr;
        Rid nameInput = R_INVALID_ID;
        Rid transportCombo = R_INVALID_ID;
        Rid stdioGroup = R_INVALID_ID;
        Rid commandInput = R_INVALID_ID;
        Rid argsInput = R_INVALID_ID;
        Rid cwdInput = R_INVALID_ID;
        Rid envEditor = R_INVALID_ID;
        Rid urlGroup = R_INVALID_ID;
        Rid urlInput = R_INVALID_ID;
        Rid headersEditor = R_INVALID_ID;
        Rid enabledCheck = R_INVALID_ID;
        Rid errorLabel = R_INVALID_ID;
        nlohmann::json result;
        std::string addedName;
    } state;

    state.existing = &existing;

    Rid content = Rwidget_create(R_WIDGET_BORDER);
    Rborder_set_padding(content, 20.0f, 16.0f, 20.0f, 16.0f);
    Rborder_set_corner_radius(content, 12.0f, 12.0f, 12.0f, 12.0f);
    Rborder_set_material(content, R_MATERIAL_SOLID);
    float wr = 0.0f, wg = 0.0f, wb = 0.0f, wa = 1.0f;
    Rtheme_get_color(R_COLOR_WINDOW, &wr, &wg, &wb, &wa);
    Rborder_set_background(content, wr, wg, wb, 1.0f);
    float br = 0.5f, bg = 0.5f, bb = 0.5f, ba = 1.0f;
    Rtheme_get_color(R_COLOR_BORDER, &br, &bg, &bb, &ba);
    Rborder_set_outline(content, 1.0f, br, bg, bb, ba * 0.8f);
    Rwidget_set_size(content, 520.0f, -1.0f);

    Rid rootBox = Rwidget_create(R_WIDGET_VBOX);
    Rpanel_set_spacing(rootBox, 10.0f);

    Rid titleLabel = Rlabel_create(Rtr("settings.llm.mcp_dialog.title"));
    Rlabel_set_text_size(titleLabel, 16.0f);
    Rwidget_add_child(rootBox, titleLabel);
    Rwidget_add_child(rootBox, Rwidget_create(R_WIDGET_SEPARATOR));

    const auto makeFieldRow = [&](const char *labelKey, Rid control) {
        Rid row = Rwidget_create(R_WIDGET_HBOX);
        Rpanel_set_spacing(row, 12.0f);
        Rid lbl = Rlabel_create(Rtr(labelKey));
        Rwidget_set_size(lbl, 128.0f, -1.0f);
        Rslot_set_valign(lbl, R_VALIGN_CENTER);
        Rwidget_add_child(row, lbl);
        Rslot_set_fill(control, 1.0f);
        Rwidget_add_child(row, control);
        Rslot_set_halign(row, R_HALIGN_FILL);
        return row;
    };

    state.nameInput = Rwidget_create(R_WIDGET_TEXT_INPUT);
    Rtext_input_set_placeholder(state.nameInput,
                                Rtr("settings.llm.mcp_dialog.name_ph"));
    Rwidget_add_child(
        rootBox, makeFieldRow("settings.llm.mcp_dialog.name", state.nameInput));

    state.transportCombo = Rwidget_create(R_WIDGET_COMBO_BOX);
    Rcombo_box_add_item(state.transportCombo, "stdio");
    Rcombo_box_add_item(state.transportCombo, "http");
    Rcombo_box_add_item(state.transportCombo, "sse");
    Rcombo_box_set_selected(state.transportCombo, 0);
    Rwidget_add_child(rootBox, makeFieldRow("settings.llm.mcp_dialog.transport",
                                            state.transportCombo));

    // stdio fields
    state.stdioGroup = Rwidget_create(R_WIDGET_VBOX);
    Rpanel_set_spacing(state.stdioGroup, 8.0f);

    state.commandInput = Rwidget_create(R_WIDGET_TEXT_INPUT);
    Rtext_input_set_placeholder(state.commandInput,
                                Rtr("settings.llm.mcp_dialog.command_ph"));
    Rwidget_add_child(
        state.stdioGroup,
        makeFieldRow("settings.llm.mcp_dialog.command", state.commandInput));

    state.argsInput = Rwidget_create(R_WIDGET_TEXT_INPUT);
    Rtext_input_set_placeholder(state.argsInput,
                                Rtr("settings.llm.mcp_dialog.args_ph"));
    Rwidget_add_child(
        state.stdioGroup,
        makeFieldRow("settings.llm.mcp_dialog.args", state.argsInput));

    state.cwdInput = Rwidget_create(R_WIDGET_TEXT_INPUT);
    Rtext_input_set_placeholder(state.cwdInput,
                                Rtr("settings.llm.mcp_dialog.cwd_ph"));
    Rwidget_add_child(
        state.stdioGroup,
        makeFieldRow("settings.llm.mcp_dialog.cwd", state.cwdInput));

    Rid envLabel = Rlabel_create(Rtr("settings.llm.mcp_dialog.env"));
    Rlabel_set_text_size(envLabel, 12.0f);
    styleMutedLabel(envLabel);
    Rwidget_add_child(state.stdioGroup, envLabel);
    state.envEditor = Rwidget_create(R_WIDGET_TEXT_EDITOR);
    Rwidget_set_size(state.envEditor, -1.0f, 68.0f);
    Rtext_editor_set_word_wrap(state.envEditor, R_TRUE);
    Rslot_set_halign(state.envEditor, R_HALIGN_FILL);
    Rwidget_add_child(state.stdioGroup, state.envEditor);
    Rslot_set_halign(state.stdioGroup, R_HALIGN_FILL);
    Rwidget_add_child(rootBox, state.stdioGroup);

    // http / sse fields
    state.urlGroup = Rwidget_create(R_WIDGET_VBOX);
    Rpanel_set_spacing(state.urlGroup, 8.0f);

    state.urlInput = Rwidget_create(R_WIDGET_TEXT_INPUT);
    Rtext_input_set_placeholder(state.urlInput, "https://example.com/mcp");
    Rwidget_add_child(
        state.urlGroup,
        makeFieldRow("settings.llm.mcp_dialog.url", state.urlInput));

    Rid headersLabel = Rlabel_create(Rtr("settings.llm.mcp_dialog.headers"));
    Rlabel_set_text_size(headersLabel, 12.0f);
    styleMutedLabel(headersLabel);
    Rwidget_add_child(state.urlGroup, headersLabel);
    state.headersEditor = Rwidget_create(R_WIDGET_TEXT_EDITOR);
    Rwidget_set_size(state.headersEditor, -1.0f, 68.0f);
    Rtext_editor_set_word_wrap(state.headersEditor, R_TRUE);
    Rslot_set_halign(state.headersEditor, R_HALIGN_FILL);
    Rwidget_add_child(state.urlGroup, state.headersEditor);
    Rslot_set_halign(state.urlGroup, R_HALIGN_FILL);
    Rwidget_set_visibility(state.urlGroup, R_COLLAPSED);
    Rwidget_add_child(rootBox, state.urlGroup);

    state.enabledCheck =
        Rcheckbox_create(Rtr("settings.llm.mcp_dialog.enabled"));
    Rcheckbox_set_style(state.enabledCheck, R_CHECKBOX_SWITCH);
    Rcheckbox_set_checked(state.enabledCheck, R_TRUE);
    Rwidget_add_child(rootBox, state.enabledCheck);

    state.errorLabel = Rlabel_create("");
    Rlabel_set_text_size(state.errorLabel, 12.0f);
    Rlabel_set_wrap(state.errorLabel, R_TRUE);
    Rwidget_set_color(state.errorLabel, R_COLOR_TEXT, 0.90f, 0.25f, 0.25f,
                      1.0f);
    Rwidget_set_visibility(state.errorLabel, R_COLLAPSED);
    Rslot_set_halign(state.errorLabel, R_HALIGN_FILL);
    Rwidget_add_child(rootBox, state.errorLabel);

    Rcombo_box_set_changed_callback(
        state.transportCombo,
        [](Rid, int index, void *userData) {
            auto *s = static_cast<McpDialogState *>(userData);
            const bool isStdio = (index == 0);
            Rwidget_set_visibility(s->stdioGroup,
                                   isStdio ? R_VISIBLE : R_COLLAPSED);
            Rwidget_set_visibility(s->urlGroup,
                                   isStdio ? R_COLLAPSED : R_VISIBLE);
        },
        &state);

    Rid actionRow = Rwidget_create(R_WIDGET_HBOX);
    Rpanel_set_spacing(actionRow, 8.0f);
    Rid spacer = Rwidget_create(R_WIDGET_SPACER);
    Rslot_set_fill(spacer, 1.0f);
    Rwidget_add_child(actionRow, spacer);

    Rid cancelBtn = Rbutton_create(Rtr("settings.llm.mcp_dialog.cancel"));
    Rbutton_set_style(cancelBtn, R_BUTTON_FLAT);
    Rbutton_set_clicked_callback(
        cancelBtn, [](Rid btn, void *) { Rdialog_close(btn, 0); }, nullptr);
    Rwidget_add_child(actionRow, cancelBtn);

    Rid confirmBtn = Rbutton_create(Rtr("settings.llm.mcp_dialog.confirm"));
    Rbutton_set_style(confirmBtn, R_BUTTON_PRIMARY);
    Rbutton_set_clicked_callback(
        confirmBtn,
        [](Rid btn, void *userData) {
            auto *s = static_cast<McpDialogState *>(userData);
            const auto showErr = [&](const std::string &msg) {
                Rlabel_set_text(s->errorLabel, msg.c_str());
                Rwidget_set_visibility(s->errorLabel, R_VISIBLE);
            };
            const char *rawName = Rtext_input_get_text(s->nameInput);
            const std::string name = mcpTrimCopy(rawName ? rawName : "");
            if (name.empty() || name.size() > 100) {
                showErr(Rtr("settings.llm.mcp_dialog.err_name"));
                return;
            }
            if (s->existing && s->existing->is_array()) {
                for (const auto &item : *s->existing) {
                    if (item.is_object() &&
                        item.value("name", std::string{}) == name)
                    {
                        const char *arg = name.c_str();
                        showErr(Rtr_format(
                            "settings.llm.mcp_dialog.err_duplicate", &arg, 1));
                        return;
                    }
                }
            }
            const int transportIdx =
                std::clamp(Rcombo_box_get_selected(s->transportCombo), 0, 2);
            const char *transport = transportIdx == 0
                                        ? "stdio"
                                        : (transportIdx == 1 ? "http" : "sse");
            const bool enabled =
                Rcheckbox_is_checked(s->enabledCheck) == R_TRUE;

            nlohmann::json entry = {
                {"name", name},
                {"transport", transport},
                {"enabled", enabled},
            };

            if (transportIdx == 0) {
                const char *rawCmd = Rtext_input_get_text(s->commandInput);
                const std::string cmd = mcpTrimCopy(rawCmd ? rawCmd : "");
                if (cmd.empty() || cmd.size() > 1024) {
                    showErr(Rtr("settings.llm.mcp_dialog.err_command"));
                    return;
                }
                entry["command"] = cmd;
                const char *rawArgs = Rtext_input_get_text(s->argsInput);
                const auto args = parseMcpArgs(rawArgs ? rawArgs : "");
                if (!args.empty()) {
                    entry["args"] = args;
                }
                const char *rawCwd = Rtext_input_get_text(s->cwdInput);
                const std::string cwd = mcpTrimCopy(rawCwd ? rawCwd : "");
                if (!cwd.empty()) {
                    entry["cwd"] = cwd;
                }
                const char *rawEnv = Rtext_editor_get_text(s->envEditor);
                nlohmann::json envObj;
                std::string badLine;
                if (!parseMcpKeyValues(rawEnv ? rawEnv : "", '=', '\0', envObj,
                                       badLine))
                {
                    const char *arg = badLine.c_str();
                    showErr(
                        Rtr_format("settings.llm.mcp_dialog.err_kv", &arg, 1));
                    return;
                }
                if (!envObj.empty()) {
                    entry["env"] = std::move(envObj);
                }
            }
            else {
                const char *rawUrl = Rtext_input_get_text(s->urlInput);
                const std::string url = mcpTrimCopy(rawUrl ? rawUrl : "");
                if (url.empty() || url.size() > 2048 ||
                    (!url.starts_with("http://") &&
                     !url.starts_with("https://")))
                {
                    showErr(Rtr("settings.llm.mcp_dialog.err_url"));
                    return;
                }
                entry["url"] = url;
                const char *rawHeaders =
                    Rtext_editor_get_text(s->headersEditor);
                nlohmann::json headersObj;
                std::string badLine;
                if (!parseMcpKeyValues(rawHeaders ? rawHeaders : "", ':', '=',
                                       headersObj, badLine))
                {
                    const char *arg = badLine.c_str();
                    showErr(
                        Rtr_format("settings.llm.mcp_dialog.err_kv", &arg, 1));
                    return;
                }
                if (!headersObj.empty()) {
                    entry["headers"] = std::move(headersObj);
                }
            }

            s->result = std::move(entry);
            s->addedName = name;
            Rdialog_close(btn, 1);
        },
        &state);
    Rwidget_add_child(actionRow, confirmBtn);
    Rslot_set_halign(actionRow, R_HALIGN_FILL);
    Rwidget_add_child(rootBox, actionRow);

    Rwidget_add_child(content, rootBox);
    if (Rdialog_run(window, content) == 1 && state.result.is_object()) {
        existing.push_back(std::move(state.result));
        Rtext_editor_set_text(m_mcpServersEditor, existing.dump(2).c_str());
        const char *nameArg = state.addedName.c_str();
        Rlabel_set_text(
            m_statusLabel,
            Rtr_format("settings.llm.mcp_dialog.added", &nameArg, 1));
    }
}

void SettingsPage::saveSettings()
{
    if (!m_configStore) {
        return;
    }

    const int modeIndex = std::clamp(Rcombo_box_get_selected(m_modeCombo), 0,
                                     static_cast<int>(kModeIds.size()) - 1);

    const int langIndex =
        std::clamp(Rcombo_box_get_selected(m_languageCombo), 0,
                   static_cast<int>(kLanguageIds.size()) - 1);

    const int ttsIdx =
        std::clamp(Rcombo_box_get_selected(m_ttsProviderCombo), 0,
                   static_cast<int>(kTtsProviderIds.size()) - 1);
    const std::string ttsVoice = Rcombo_box_get_text(m_ttsEdgeVoiceCombo)
                                     ? Rcombo_box_get_text(m_ttsEdgeVoiceCombo)
                                     : "";

    nlohmann::json patch = {
        {"language", kLanguageIds[static_cast<size_t>(langIndex)]},
        {"activeMode", kModeIds[static_cast<size_t>(modeIndex)]},
        {"ttsProvider", kTtsProviderIds[static_cast<size_t>(ttsIdx)]},
        {"triggerHotkey", Rtext_input_get_text(m_triggerHotkeyInput)
                              ? Rtext_input_get_text(m_triggerHotkeyInput)
                              : ""},
        {"revisionHotkey", Rtext_input_get_text(m_revisionHotkeyInput)
                               ? Rtext_input_get_text(m_revisionHotkeyInput)
                               : ""},
        {"screenshotHotkey", Rtext_input_get_text(m_screenshotHotkeyInput)
                                 ? Rtext_input_get_text(m_screenshotHotkeyInput)
                                 : ""},
        {"screenshotFormat",
         kScreenshotFormatIds[static_cast<size_t>(
             std::clamp(Rcombo_box_get_selected(m_screenshotFormatCombo), 0,
                        static_cast<int>(kScreenshotFormatIds.size()) - 1))]},
        {"voiceControlKeywordsEnabled",
         Rcheckbox_is_checked(m_keywordsEnabledCheck) == R_TRUE},
        {"voiceStopAsrKeyword",
         Rtext_input_get_text(m_stopAsrKeywordInput)
             ? Rtext_input_get_text(m_stopAsrKeywordInput)
             : ""},
        {"voiceStopLlmKeyword",
         Rtext_input_get_text(m_stopLlmKeywordInput)
             ? Rtext_input_get_text(m_stopLlmKeywordInput)
             : ""},
        {"voiceStopOcrLlmKeyword",
         Rtext_input_get_text(m_stopOcrLlmKeywordInput)
             ? Rtext_input_get_text(m_stopOcrLlmKeywordInput)
             : ""},
        {"voiceSendKeyword", Rtext_input_get_text(m_sendKeywordInput)
                                 ? Rtext_input_get_text(m_sendKeywordInput)
                                 : ""},
        {"wakeWordEnabled",
         Rcheckbox_is_checked(m_wakeWordEnabledCheck) == R_TRUE},
        {"wakeWordLanguage",
         Rcombo_box_get_selected(m_wakeLangCombo) == 1 ? "en" : "zh"},
        {"wakeWord", Rtext_input_get_text(m_wakeWordInput)
                         ? Rtext_input_get_text(m_wakeWordInput)
                         : ""},
        {"overlayOpacity",
         std::round(Rslider_get_value(m_opacitySlider) * 100.0) / 100.0},
        {"useClipboard", Rcheckbox_is_checked(m_useClipboardCheck) == R_TRUE},
        {"copyToClipboard",
         Rcheckbox_is_checked(m_copyClipboardCheck) == R_TRUE},
        {"restoreClipboard",
         Rcheckbox_is_checked(m_restoreClipboardCheck) == R_TRUE},
        {"preferAccessibilityOverOcr",
         Rcheckbox_is_checked(m_preferAccessibilityCheck) == R_TRUE},
        {"ocrEnglishWordsOnly",
         Rcheckbox_is_checked(m_ocrEnglishOnlyCheck) == R_TRUE},
        {"startMinimized",
         Rcheckbox_is_checked(m_startMinimizedCheck) == R_TRUE},
        {"llmSystemPrompt",
         m_llmSystemPromptEditor != R_INVALID_ID &&
                 Rtext_editor_get_text(m_llmSystemPromptEditor)
             ? Rtext_editor_get_text(m_llmSystemPromptEditor)
             : ""},
        {"llmUserPrompt", m_llmUserPromptEditor != R_INVALID_ID &&
                                  Rtext_editor_get_text(m_llmUserPromptEditor)
                              ? Rtext_editor_get_text(m_llmUserPromptEditor)
                              : ""},
        {"assistantZennyTools",
         m_assistantZennyToolsCheck != R_INVALID_ID &&
             Rcheckbox_is_checked(m_assistantZennyToolsCheck) == R_TRUE},
        {"assistantShellTool",
         m_assistantShellToolCheck != R_INVALID_ID &&
             Rcheckbox_is_checked(m_assistantShellToolCheck) == R_TRUE},
        {"assistantShellApproval",
         m_assistantShellConfirmCheck != R_INVALID_ID &&
                 Rcheckbox_is_checked(m_assistantShellConfirmCheck) == R_TRUE
             ? "ask"
             : "always"},
    };

    if (m_mcpServersEditor != R_INVALID_ID) {
        const char *rawMcp = Rtext_editor_get_text(m_mcpServersEditor);
        const std::string mcpText = rawMcp ? rawMcp : "";
        if (mcpText.find_first_not_of(" \t\r\n") == std::string::npos) {
            patch["mcpServers"] = nlohmann::json::array();
        }
        else {
            try {
                auto parsed = nlohmann::json::parse(mcpText);
                if (!parsed.is_array()) {
                    Rlabel_set_text(m_statusLabel,
                                    Rtr("settings.llm.mcp_servers_invalid"));
                    return;
                }
                patch["mcpServers"] = std::move(parsed);
            }
            catch (const std::exception &) {
                Rlabel_set_text(m_statusLabel,
                                Rtr("settings.llm.mcp_servers_invalid"));
                return;
            }
        }
    }

    const char *rawPasteDelay = m_pasteDelayInput != R_INVALID_ID
                                    ? Rtext_input_get_text(m_pasteDelayInput)
                                    : nullptr;
    if (rawPasteDelay && *rawPasteDelay) {
        try {
            std::size_t parsedLen = 0;
            const std::string delayStr(rawPasteDelay);
            const int delayVal = std::stoi(delayStr, &parsedLen);
            if (parsedLen != delayStr.size() || delayVal < 0 || delayVal > 5000)
            {
                Rlabel_set_text(m_statusLabel,
                                Rtr("settings.overlay.paste_delay_invalid"));
                return;
            }
            patch["pasteDelayMs"] = delayVal;
        }
        catch (...) {
            Rlabel_set_text(m_statusLabel,
                            Rtr("settings.overlay.paste_delay_invalid"));
            return;
        }
    }
    else {
        patch["pasteDelayMs"] = 0;
    }

    const char *rawHistoryRounds =
        m_llmHistoryRoundsInput != R_INVALID_ID
            ? Rtext_input_get_text(m_llmHistoryRoundsInput)
            : nullptr;
    if (rawHistoryRounds && *rawHistoryRounds) {
        try {
            std::size_t parsedLen = 0;
            const std::string roundsStr(rawHistoryRounds);
            const int roundsVal = std::stoi(roundsStr, &parsedLen);
            if (parsedLen != roundsStr.size() || roundsVal < 0 ||
                roundsVal > 100)
            {
                Rlabel_set_text(m_statusLabel,
                                Rtr("settings.llm.history_rounds_invalid"));
                return;
            }
            patch["llmHistoryRounds"] = roundsVal;
        }
        catch (...) {
            Rlabel_set_text(m_statusLabel,
                            Rtr("settings.llm.history_rounds_invalid"));
            return;
        }
    }
    else {
        patch["llmHistoryRounds"] = 0;
    }

    const char *rawMaxIterations =
        m_assistantMaxIterationsInput != R_INVALID_ID
            ? Rtext_input_get_text(m_assistantMaxIterationsInput)
            : nullptr;
    if (rawMaxIterations && *rawMaxIterations) {
        try {
            std::size_t parsedLen = 0;
            const std::string iterStr(rawMaxIterations);
            const int iterVal = std::stoi(iterStr, &parsedLen);
            if (parsedLen != iterStr.size() || iterVal < 1 || iterVal > 200) {
                Rlabel_set_text(m_statusLabel,
                                Rtr("settings.llm.max_iterations_invalid"));
                return;
            }
            patch["assistantMaxIterations"] = iterVal;
        }
        catch (...) {
            Rlabel_set_text(m_statusLabel,
                            Rtr("settings.llm.max_iterations_invalid"));
            return;
        }
    }
    else {
        patch["assistantMaxIterations"] = 50;
    }

    nlohmann::json hotwordsArray = nlohmann::json::array();
    const char *rawHotwords = m_hotwordsEditor != R_INVALID_ID
                                  ? Rtext_editor_get_text(m_hotwordsEditor)
                                  : nullptr;
    if (rawHotwords && *rawHotwords) {
        std::string_view hwView(rawHotwords);
        std::size_t hwPos = 0;
        const auto isSpace = [](char c) {
            return c == ' ' || c == '\t' || c == '\r' || c == '\n';
        };
        while (hwPos < hwView.size()) {
            while (hwPos < hwView.size() && isSpace(hwView[hwPos])) {
                ++hwPos;
            }
            if (hwPos >= hwView.size()) {
                break;
            }
            std::size_t hwEnd = hwPos;
            while (hwEnd < hwView.size() && !isSpace(hwView[hwEnd])) {
                ++hwEnd;
            }
            hotwordsArray.push_back(
                std::string(hwView.substr(hwPos, hwEnd - hwPos)));
            hwPos = hwEnd;
        }
    }
    patch["hotwords"] = std::move(hotwordsArray);

    if (!ttsVoice.empty()) {
        patch["ttsEdgeVoice"] = ttsVoice;
    }

    const int asrIdx = Rcombo_box_get_selected(m_asrCombo);
    if (asrIdx >= 0 && asrIdx < static_cast<int>(m_asrIds.size())) {
        patch["asrProviderId"] = m_asrIds[static_cast<size_t>(asrIdx)];
    }

    const int providerIdx = Rcombo_box_get_selected(m_providerCombo);
    if (providerIdx >= 0 &&
        providerIdx < static_cast<int>(m_providerIds.size()))
    {
        patch["llmProviderId"] =
            m_providerIds[static_cast<size_t>(providerIdx)];
    }

    nlohmann::json regexRules = nlohmann::json::array();
    const char *rawRegex = m_regexEditor != R_INVALID_ID
                               ? Rtext_editor_get_text(m_regexEditor)
                               : nullptr;
    if (rawRegex && *rawRegex) {
        const auto trimSpaces = [](std::string_view sv) {
            while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' ||
                                   sv.front() == '\r'))
            {
                sv.remove_prefix(1);
            }
            while (!sv.empty() &&
                   (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r'))
            {
                sv.remove_suffix(1);
            }
            return sv;
        };
        std::string_view view(rawRegex);
        std::size_t pos = 0;
        while (pos <= view.size()) {
            std::size_t end = view.find('\n', pos);
            if (end == std::string_view::npos) {
                end = view.size();
            }
            const auto line = trimSpaces(view.substr(pos, end - pos));
            if (!line.empty()) {
                const auto sep = line.find("=>");
                if (sep == std::string_view::npos) {
                    Rlabel_set_text(m_statusLabel,
                                    Rtr("settings.regex.invalid_line"));
                    return;
                }
                const auto pattern = trimSpaces(line.substr(0, sep));
                const auto replacement = trimSpaces(line.substr(sep + 2));
                if (pattern.empty()) {
                    Rlabel_set_text(m_statusLabel,
                                    Rtr("settings.regex.invalid_line"));
                    return;
                }
                regexRules.push_back(
                    {{"pattern", std::string(pattern)},
                     {"replacement", std::string(replacement)}});
            }
            if (end == view.size()) {
                break;
            }
            pos = end + 1;
        }
    }
    patch["regexReplacements"] = std::move(regexRules);

    std::string error;
    if (!m_configStore->applyPatch(patch, error)) {
        const char *err = error.c_str();
        Rlabel_set_text(m_statusLabel,
                        Rtr_format("settings.save_failed", &err, 1));
        return;
    }

    const std::string endpoint = Rtext_input_get_text(m_endpointInput)
                                     ? Rtext_input_get_text(m_endpointInput)
                                     : "";
    const std::string model = Rcombo_box_get_text(m_modelCombo)
                                  ? Rcombo_box_get_text(m_modelCombo)
                                  : "";
    const std::string apiKey = Rtext_input_get_text(m_apiKeyInput)
                                   ? Rtext_input_get_text(m_apiKeyInput)
                                   : "";
    std::optional<std::string> apiFormat;
    if (m_apiFormatCombo != R_INVALID_ID && providerIdx >= 0 &&
        providerIdx < static_cast<int>(m_providerIds.size()) &&
        m_providerIds[static_cast<size_t>(providerIdx)] == "custom")
    {
        apiFormat = Rcombo_box_get_selected(m_apiFormatCombo) == 1 ? "gemini"
                                                                   : "openai";
    }
    if (!endpoint.empty() && !model.empty()) {
        if (auto res = m_configStore->updateLlmProvider(
                core::LlmProviderUpdate{endpoint, model, apiKey, apiFormat});
            !res)
        {
            const char *err = res.error().c_str();
            Rlabel_set_text(m_statusLabel,
                            Rtr_format("settings.llm_failed", &err, 1));
            return;
        }
    }

    if (asrIdx >= 0 && asrIdx < static_cast<int>(m_asrIds.size())) {
        const auto doc = m_configStore->document();
        const auto presets = doc.value("asrPresets", nlohmann::json::object());
        const auto &asrId = m_asrIds[static_cast<size_t>(asrIdx)];
        if (presets.contains(asrId) && presets.at(asrId).value("online", false))
        {
            const std::string asrEndpoint =
                m_asrEndpointInput != R_INVALID_ID &&
                        Rtext_input_get_text(m_asrEndpointInput)
                    ? Rtext_input_get_text(m_asrEndpointInput)
                    : "";
            const std::string asrModel =
                m_asrModelCombo != R_INVALID_ID &&
                        Rcombo_box_get_text(m_asrModelCombo)
                    ? Rcombo_box_get_text(m_asrModelCombo)
                    : "";
            const std::string asrApiKey =
                m_asrApiKeyInput != R_INVALID_ID &&
                        Rtext_input_get_text(m_asrApiKeyInput)
                    ? Rtext_input_get_text(m_asrApiKeyInput)
                    : "";
            if (!asrEndpoint.empty() && !asrModel.empty()) {
                if (auto res = m_configStore->updateAsrProvider(
                        core::AsrProviderUpdate{asrEndpoint, asrModel,
                                                asrApiKey});
                    !res)
                {
                    const char *err = res.error().c_str();
                    Rlabel_set_text(
                        m_statusLabel,
                        Rtr_format("settings.speech.online_failed", &err, 1));
                    return;
                }
            }
        }
    }

    Rlabel_set_text(m_statusLabel, Rtr("settings.saved"));
    if (m_onSaved) {
        m_onSaved();
    }

    // Auto-download missing selected model when saving settings.
    if (!m_installer.status().running) {
        const auto doc = m_configStore->document();
        const auto settings = doc.value("settings", nlohmann::json::object());
        if (ttsIdx == 1) {
            const auto meloDir = settings.value(
                "ttsMeloModelDirName", std::string{"vits-melo-tts-zh_en"});
            if (!isModelInstalled(meloDir, {"model.onnx", "tokens.txt"})) {
                startMeloDownload();
                return;
            }
        }
        if (asrIdx >= 0 && asrIdx < static_cast<int>(m_asrIds.size())) {
            const auto asrPresets =
                doc.value("asrPresets", nlohmann::json::object());
            const auto &asrId = m_asrIds[static_cast<size_t>(asrIdx)];
            if (asrPresets.contains(asrId) && asrPresets.at(asrId).is_object())
            {
                const auto &preset = asrPresets.at(asrId);
                const auto dir = preset.value("modelDirName", std::string{});
                std::vector<std::string> files;
                if (preset.contains("files") && preset.at("files").is_object())
                {
                    for (const auto &entry : preset.at("files").items()) {
                        if (entry.value().is_string() &&
                            !entry.value().get<std::string>().empty())
                        {
                            files.push_back(entry.value().get<std::string>());
                        }
                    }
                }
                if (!dir.empty() && !isModelInstalled(dir, files)) {
                    startAsrDownload();
                }
            }
        }
    }
}

void SettingsPage::populateApiFormatCombo()
{
    if (m_apiFormatCombo == R_INVALID_ID) {
        return;
    }
    const int selected = std::max(0, Rcombo_box_get_selected(m_apiFormatCombo));
    Rcombo_box_clear_items(m_apiFormatCombo);
    Rcombo_box_add_item(m_apiFormatCombo,
                        Rtr("settings.llm.api_format.openai"));
    Rcombo_box_add_item(m_apiFormatCombo,
                        Rtr("settings.llm.api_format.gemini"));
    Rcombo_box_set_selected(m_apiFormatCombo, std::clamp(selected, 0, 1));
}

void SettingsPage::populateModeCombo()
{
    if (m_modeCombo == R_INVALID_ID) {
        return;
    }
    const int selected = std::max(0, Rcombo_box_get_selected(m_modeCombo));
    Rcombo_box_clear_items(m_modeCombo);
    for (const char *key : kModeLabelKeys) {
        Rcombo_box_add_item(m_modeCombo, Rtr(key));
    }
    Rcombo_box_set_selected(
        m_modeCombo,
        std::clamp(selected, 0, static_cast<int>(kModeLabelKeys.size()) - 1));
}

void SettingsPage::populateLanguageCombo()
{
    if (m_languageCombo == R_INVALID_ID) {
        return;
    }
    const int selected = std::max(0, Rcombo_box_get_selected(m_languageCombo));
    Rcombo_box_clear_items(m_languageCombo);
    for (const char *key : kLanguageLabelKeys) {
        Rcombo_box_add_item(m_languageCombo, Rtr(key));
    }
    Rcombo_box_set_selected(
        m_languageCombo,
        std::clamp(selected, 0,
                   static_cast<int>(kLanguageLabelKeys.size()) - 1));
}

void SettingsPage::populateTtsProviderCombo()
{
    if (m_ttsProviderCombo == R_INVALID_ID) {
        return;
    }
    const int selected =
        std::max(0, Rcombo_box_get_selected(m_ttsProviderCombo));
    Rcombo_box_clear_items(m_ttsProviderCombo);
    for (const char *key : kTtsProviderLabelKeys) {
        Rcombo_box_add_item(m_ttsProviderCombo, Rtr(key));
    }
    Rcombo_box_set_selected(
        m_ttsProviderCombo,
        std::clamp(selected, 0,
                   static_cast<int>(kTtsProviderLabelKeys.size()) - 1));
}

void SettingsPage::onLanguageSelected(int index)
{
    if (index < 0 || index >= static_cast<int>(kLanguageIds.size())) {
        return;
    }
    applyAppLanguage(kLanguageIds[static_cast<size_t>(index)]);
    refreshLocale();
    if (m_onLanguageChanged) {
        m_onLanguageChanged();
    }
}

void SettingsPage::refreshLocale()
{
    populateApiFormatCombo();
    populateModeCombo();
    populateLanguageCombo();
    populateCaptureCombos();
    populateTtsProviderCombo();
    updateModelInstallStatus();
}

void SettingsPage::populateCaptureCombos()
{
    const auto repopulate = [](Rid combo, const auto &items,
                               const auto &labelOf) {
        if (combo == R_INVALID_ID) {
            return;
        }
        const int selected = std::max(0, Rcombo_box_get_selected(combo));
        Rcombo_box_clear_items(combo);
        for (const auto &item : items) {
            const std::string label = labelOf(item);
            Rcombo_box_add_item(combo, label.c_str());
        }
        Rcombo_box_set_selected(combo, selected);
    };
    repopulate(m_screenshotFormatCombo, kScreenshotFormatLabelKeys,
               [](const char *key) { return std::string(Rtr(key)); });
}

void SettingsPage::populateEdgeVoiceCombo()
{
    if (m_ttsEdgeVoiceCombo == R_INVALID_ID) {
        return;
    }
    const char *current = Rcombo_box_get_text(m_ttsEdgeVoiceCombo);
    const std::string saved = current ? current : "";
    Rcombo_box_clear_items(m_ttsEdgeVoiceCombo);
    for (const char *voice : kEdgeVoices) {
        Rcombo_box_add_item(m_ttsEdgeVoiceCombo, voice);
    }
    if (!saved.empty()) {
        Rcombo_box_set_text(m_ttsEdgeVoiceCombo, saved.c_str());
    }
}

bool SettingsPage::isModelInstalled(
    const std::string &directory,
    const std::vector<std::string> &requiredFiles) const
{
    if (directory.empty()) {
        return false;
    }
    std::error_code ec;
    const auto checkRoot = [&](const std::filesystem::path &root) {
        const auto dir = root / std::filesystem::u8path(directory);
        if (!std::filesystem::is_directory(dir, ec)) {
            return false;
        }
        for (const auto &file : requiredFiles) {
            if (!std::filesystem::exists(dir / std::filesystem::u8path(file),
                                         ec))
            {
                return false;
            }
        }
        return true;
    };
    return checkRoot(core::appDataDir() / "models") ||
           checkRoot(std::filesystem::current_path(ec) / "models");
}

void SettingsPage::refreshAsrOnlineFields()
{
    const int index =
        m_asrCombo != R_INVALID_ID ? Rcombo_box_get_selected(m_asrCombo) : -1;
    bool online = false;
    nlohmann::json preset = nlohmann::json::object();
    if (m_configStore && index >= 0 &&
        index < static_cast<int>(m_asrIds.size()))
    {
        const auto document = m_configStore->document();
        const auto presets =
            document.value("asrPresets", nlohmann::json::object());
        const auto &id = m_asrIds[static_cast<size_t>(index)];
        if (presets.contains(id) && presets.at(id).is_object()) {
            online = presets.at(id).value("online", false);
            if (online) {
                preset = presets.at(id);
            }
        }
    }
    for (const Rid row : {m_asrEndpointRow, m_asrApiKeyRow, m_asrModelRow}) {
        if (row != R_INVALID_ID) {
            Rwidget_set_visibility(row, online ? R_VISIBLE : R_COLLAPSED);
        }
    }
    if (!online) {
        return;
    }
    if (m_asrEndpointInput != R_INVALID_ID) {
        Rtext_input_set_text(m_asrEndpointInput,
                             preset.value("endpoint", std::string{}).c_str());
    }
    if (m_asrApiKeyInput != R_INVALID_ID) {
        Rtext_input_set_text(m_asrApiKeyInput,
                             preset.value("apiKey", std::string{}).c_str());
    }
    if (m_asrModelCombo != R_INVALID_ID) {
        Rcombo_box_clear_items(m_asrModelCombo);
        const auto models = preset.value("models", nlohmann::json::object());
        for (const auto &[key, value] : models.items()) {
            (void)value;
            Rcombo_box_add_item(m_asrModelCombo, key.c_str());
        }
        Rcombo_box_set_text(
            m_asrModelCombo,
            preset.value("currentModel", std::string{}).c_str());
    }
}

void SettingsPage::updateModelInstallStatus()
{
    if (!m_configStore) {
        return;
    }
    const auto status = m_installer.status();
    if (status.running) {
        return;
    }
    const auto doc = m_configStore->document();
    const auto settings = doc.value("settings", nlohmann::json::object());

    // ASR status
    const int asrIdx = Rcombo_box_get_selected(m_asrCombo);
    bool asrInstalled = false;
    bool asrOnline = false;
    if (asrIdx >= 0 && asrIdx < static_cast<int>(m_asrIds.size())) {
        const auto asrPresets =
            doc.value("asrPresets", nlohmann::json::object());
        const auto &asrId = m_asrIds[static_cast<size_t>(asrIdx)];
        if (asrPresets.contains(asrId) && asrPresets.at(asrId).is_object()) {
            const auto &preset = asrPresets.at(asrId);
            asrOnline = preset.value("online", false);
            if (asrOnline) {
                asrInstalled = true;
            }
            else {
                const auto dir = preset.value("modelDirName", std::string{});
                std::vector<std::string> files;
                if (preset.contains("files") && preset.at("files").is_object())
                {
                    for (const auto &entry : preset.at("files").items()) {
                        if (entry.value().is_string() &&
                            !entry.value().get<std::string>().empty())
                        {
                            files.push_back(entry.value().get<std::string>());
                        }
                    }
                }
                asrInstalled = isModelInstalled(dir, files);
            }
        }
    }
    if (m_asrInstallRow != R_INVALID_ID) {
        Rwidget_set_visibility(m_asrInstallRow,
                               asrOnline ? R_COLLAPSED : R_VISIBLE);
    }
    if (m_asrInstallStatus != R_INVALID_ID) {
        Rlabel_set_text(m_asrInstallStatus,
                        Rtr(asrInstalled ? "settings.speech.installed"
                                         : "settings.speech.not_installed"));
    }
    if (m_downloadAsrBtn != R_INVALID_ID) {
        Rwidget_set_enabled(m_downloadAsrBtn, asrInstalled ? R_FALSE : R_TRUE);
    }

    // MeloTTS status
    const auto meloDir = settings.value("ttsMeloModelDirName",
                                        std::string{"vits-melo-tts-zh_en"});
    const bool meloInstalled =
        isModelInstalled(meloDir, {"model.onnx", "tokens.txt"});
    if (m_ttsMeloStatus != R_INVALID_ID) {
        Rlabel_set_text(m_ttsMeloStatus,
                        Rtr(meloInstalled ? "settings.speech.installed"
                                          : "settings.speech.not_installed"));
    }
    if (m_downloadMeloBtn != R_INVALID_ID) {
        Rwidget_set_enabled(m_downloadMeloBtn,
                            meloInstalled ? R_FALSE : R_TRUE);
    }

    // Wake-word KWS status
    const std::string wakeLang = (m_wakeLangCombo != R_INVALID_ID &&
                                  Rcombo_box_get_selected(m_wakeLangCombo) == 1)
                                     ? "en"
                                     : "zh";
    const auto wakeSpec = core::wakeWordModelSpec(wakeLang);
    const bool wakeInstalled = core::isWakeWordModelInstalled(
        core::appDataDir() / "models" / std::string(wakeSpec.dirName));
    if (m_wakeModelStatus != R_INVALID_ID) {
        Rlabel_set_text(m_wakeModelStatus,
                        Rtr(wakeInstalled ? "settings.speech.installed"
                                          : "settings.speech.not_installed"));
    }
    if (m_downloadWakeModelBtn != R_INVALID_ID) {
        Rwidget_set_enabled(m_downloadWakeModelBtn,
                            wakeInstalled ? R_FALSE : R_TRUE);
    }
}

void SettingsPage::startAsrDownload()
{
    if (!m_configStore || m_installer.status().running) {
        return;
    }
    const int asrIdx = Rcombo_box_get_selected(m_asrCombo);
    if (asrIdx < 0 || asrIdx >= static_cast<int>(m_asrIds.size())) {
        return;
    }
    const auto doc = m_configStore->document();
    const auto asrPresets = doc.value("asrPresets", nlohmann::json::object());
    const auto &asrId = m_asrIds[static_cast<size_t>(asrIdx)];
    if (!asrPresets.contains(asrId) || !asrPresets.at(asrId).is_object()) {
        return;
    }
    const auto &preset = asrPresets.at(asrId);
    if (preset.value("online", false)) {
        return;
    }
    core::ModelInstallRequest req;
    req.id = asrId;
    req.url = preset.value("url", std::string{});
    req.directory = preset.value("modelDirName", std::string{});
    req.modelsRoot = core::appDataDir() / "models";
    if (preset.contains("files") && preset.at("files").is_object()) {
        for (const auto &entry : preset.at("files").items()) {
            if (entry.value().is_string() &&
                !entry.value().get<std::string>().empty())
            {
                req.requiredFiles.push_back(entry.value().get<std::string>());
            }
        }
    }
    if (auto res = m_installer.start(std::move(req)); !res) {
        const char *err = res.error().c_str();
        Rlabel_set_text(m_asrInstallStatus,
                        Rtr_format("settings.speech.download_failed", &err, 1));
        return;
    }
    m_activeInstallTarget = "asr";
    Rwidget_set_enabled(m_downloadAsrBtn, R_FALSE);
    Rwidget_set_enabled(m_downloadMeloBtn, R_FALSE);
    if (m_installTimer == R_INVALID_ID) {
        m_installTimer = Rtimer_create(
            0.2, R_TRUE,
            [](Rid, void *userData) {
                static_cast<SettingsPage *>(userData)->pollInstallProgress();
            },
            this);
    }
    pollInstallProgress();
}

void SettingsPage::startMeloDownload()
{
    if (!m_configStore || m_installer.status().running) {
        return;
    }
    const auto doc = m_configStore->document();
    const auto settings = doc.value("settings", nlohmann::json::object());
    core::ModelInstallRequest req;
    req.id = "vits-melo-tts-zh_en";
    req.directory = settings.value("ttsMeloModelDirName",
                                   std::string{"vits-melo-tts-zh_en"});
    req.url = settings.value(
        "ttsMeloModelUrl",
        std::string{"https://github.com/k2-fsa/sherpa-onnx/releases/download/"
                    "tts-models/vits-melo-tts-zh_en.tar.bz2"});
    req.modelsRoot = core::appDataDir() / "models";
    req.requiredFiles = {"model.onnx", "tokens.txt"};
    if (auto res = m_installer.start(std::move(req)); !res) {
        const char *err = res.error().c_str();
        Rlabel_set_text(m_ttsMeloStatus,
                        Rtr_format("settings.speech.download_failed", &err, 1));
        return;
    }
    m_activeInstallTarget = "melo";
    Rwidget_set_enabled(m_downloadAsrBtn, R_FALSE);
    Rwidget_set_enabled(m_downloadMeloBtn, R_FALSE);
    Rwidget_set_enabled(m_downloadWakeModelBtn, R_FALSE);
    if (m_installTimer == R_INVALID_ID) {
        m_installTimer = Rtimer_create(
            0.2, R_TRUE,
            [](Rid, void *userData) {
                static_cast<SettingsPage *>(userData)->pollInstallProgress();
            },
            this);
    }
    pollInstallProgress();
}

void SettingsPage::startWakeDownload()
{
    if (!m_configStore || m_installer.status().running) {
        return;
    }
    const std::string wakeLang = (m_wakeLangCombo != R_INVALID_ID &&
                                  Rcombo_box_get_selected(m_wakeLangCombo) == 1)
                                     ? "en"
                                     : "zh";
    const auto spec = core::wakeWordModelSpec(wakeLang);
    core::ModelInstallRequest req;
    req.id = std::string(spec.dirName);
    req.directory = std::string(spec.dirName);
    req.url = std::string(spec.url);
    req.modelsRoot = core::appDataDir() / "models";
    req.requiredFiles = {"tokens.txt"};
    if (auto res = m_installer.start(std::move(req)); !res) {
        const char *err = res.error().c_str();
        Rlabel_set_text(m_wakeModelStatus,
                        Rtr_format("settings.speech.download_failed", &err, 1));
        return;
    }
    m_activeInstallTarget = "wake";
    Rwidget_set_enabled(m_downloadAsrBtn, R_FALSE);
    Rwidget_set_enabled(m_downloadMeloBtn, R_FALSE);
    Rwidget_set_enabled(m_downloadWakeModelBtn, R_FALSE);
    if (m_installTimer == R_INVALID_ID) {
        m_installTimer = Rtimer_create(
            0.2, R_TRUE,
            [](Rid, void *userData) {
                static_cast<SettingsPage *>(userData)->pollInstallProgress();
            },
            this);
    }
    pollInstallProgress();
}

void SettingsPage::stopInstallTimer()
{
    if (m_installTimer != R_INVALID_ID) {
        Rtimer_destroy(m_installTimer);
        m_installTimer = R_INVALID_ID;
    }
}

void SettingsPage::pollInstallProgress()
{
    const auto status = m_installer.status();
    Rid targetLabel = m_asrInstallStatus;
    if (m_activeInstallTarget == "melo") {
        targetLabel = m_ttsMeloStatus;
    }
    else if (m_activeInstallTarget == "wake") {
        targetLabel = m_wakeModelStatus;
    }

    if (status.running) {
        if (status.phase == "extracting") {
            Rlabel_set_text(targetLabel, Rtr("settings.speech.extracting"));
        }
        else {
            const int pct =
                status.total > 0
                    ? static_cast<int>((status.received * 100) / status.total)
                    : 0;
            const std::string pctStr = std::to_string(pct);
            const std::string recMb =
                std::to_string(status.received / (1024ULL * 1024ULL));
            const std::string totMb =
                std::to_string(status.total / (1024ULL * 1024ULL));
            const char *args[3] = {pctStr.c_str(), recMb.c_str(),
                                   totMb.c_str()};
            Rlabel_set_text(targetLabel,
                            Rtr_format("settings.speech.downloading", args, 3));
        }
        return;
    }

    stopInstallTimer();
    if (!status.error.empty()) {
        const char *err = status.error.c_str();
        Rlabel_set_text(targetLabel,
                        Rtr_format("settings.speech.download_failed", &err, 1));
        Rwidget_set_enabled(m_downloadAsrBtn, R_TRUE);
        Rwidget_set_enabled(m_downloadMeloBtn, R_TRUE);
        Rwidget_set_enabled(m_downloadWakeModelBtn, R_TRUE);
        return;
    }
    updateModelInstallStatus();
}

void SettingsPage::selectCategory(int categoryIndex)
{
    if (m_switcher == R_INVALID_ID) {
        return;
    }
    const int idx = std::clamp(categoryIndex, 0, 5);
    Rswitcher_set_index(m_switcher, idx);
}

void SettingsPage::updateTokenStatsLabel()
{
    if (m_tokenStatsLabel == R_INVALID_ID) {
        return;
    }
    const auto stats = core::llmTokenStats();
    const std::string reqs = std::to_string(stats.requests);
    const std::string prompt = std::to_string(stats.promptTokens);
    const std::string completion = std::to_string(stats.completionTokens);
    const std::string total = std::to_string(stats.totalTokens);
    const std::string cached = std::to_string(stats.cacheHitTokens);
    const char *args[5] = {reqs.c_str(), prompt.c_str(), completion.c_str(),
                           total.c_str(), cached.c_str()};
    Rlabel_set_text(m_tokenStatsLabel,
                    Rtr_format("settings.llm.token_stats", args, 5));
}

void SettingsPage::onThemeSelected(int index)
{
    m_themeIndex = index;
    if (m_onThemeChanged) {
        m_onThemeChanged(index);
    }
    refreshTheme();
}

void SettingsPage::refreshTheme()
{
    for (Rid card : m_sectionCards) {
        styleThemeCard(card);
    }
    for (Rid label : m_mutedLabels) {
        styleMutedLabel(label);
    }
    stylePromptTabs();
    styleSpeechTabs();
    styleDesktopTabs();
}

void SettingsPage::startHotkeyRecord(Rid input, Rid button)
{
    if (input == R_INVALID_ID || button == R_INVALID_ID) {
        return;
    }
    const bool same = (m_recordingInput == input);
    stopHotkeyRecord();
    if (same) {
        return;
    }

    m_recordingInput = input;
    m_recordingButton = button;
    m_pendingModifierKey = R_KEY_UNKNOWN;
    Rbutton_set_text(m_recordingButton, Rtr("settings.mode.recording"));
    Rbutton_set_style(m_recordingButton, R_BUTTON_PRIMARY);
    Rwidget_set_event_callback(
        m_recordingInput,
        [](Rid, const REvent *event, void *userData) -> int {
            return static_cast<SettingsPage *>(userData)->handleHotkeyEvent(
                event);
        },
        this);
    Rwidget_focus(m_recordingInput);
}

void SettingsPage::stopHotkeyRecord()
{
    if (m_recordingInput != R_INVALID_ID) {
        Rwidget_set_event_callback(m_recordingInput, nullptr, nullptr);
        m_recordingInput = R_INVALID_ID;
    }
    if (m_recordingButton != R_INVALID_ID) {
        Rbutton_set_text(m_recordingButton, Rtr("settings.mode.record"));
        Rbutton_set_style(m_recordingButton, R_BUTTON_FLAT);
        m_recordingButton = R_INVALID_ID;
    }
    m_pendingModifierKey = R_KEY_UNKNOWN;
}

int SettingsPage::handleHotkeyEvent(const REvent *event)
{
    if (!event || m_recordingInput == R_INVALID_ID) {
        return R_FALSE;
    }
    if (event->type == R_EVENT_FOCUS_LOST) {
        stopHotkeyRecord();
        return R_FALSE;
    }
    if (event->type == R_EVENT_KEY_DOWN) {
        if (event->repeat) {
            return R_TRUE;
        }
        if (event->key == R_KEY_ESCAPE) {
            stopHotkeyRecord();
            return R_TRUE;
        }
        if ((event->key == R_KEY_BACKSPACE || event->key == R_KEY_DELETE) &&
            event->modifiers == 0)
        {
            Rtext_input_set_text(m_recordingInput, "");
            stopHotkeyRecord();
            return R_TRUE;
        }
        if (isModifierKey(event->key)) {
            m_pendingModifierKey = event->key;
            return R_TRUE;
        }
        m_pendingModifierKey = R_KEY_UNKNOWN;
        const std::string formatted =
            formatRecordedHotkey(event->key, event->modifiers);
        if (!formatted.empty()) {
            Rtext_input_set_text(m_recordingInput, formatted.c_str());
        }
        stopHotkeyRecord();
        return R_TRUE;
    }
    if (event->type == R_EVENT_KEY_UP &&
        m_pendingModifierKey != R_KEY_UNKNOWN &&
        event->key == m_pendingModifierKey)
    {
        const std::string formatted = formatRecordedHotkey(event->key, 0);
        if (!formatted.empty()) {
            Rtext_input_set_text(m_recordingInput, formatted.c_str());
        }
        stopHotkeyRecord();
        return R_TRUE;
    }
    return R_FALSE;
}

void SettingsPage::stopFetchTimer()
{
    if (m_fetchTimer != R_INVALID_ID) {
        Rtimer_destroy(m_fetchTimer);
        m_fetchTimer = R_INVALID_ID;
    }
}

void SettingsPage::fetchModels()
{
    startModelFetch(false);
}

void SettingsPage::fetchAsrModels()
{
    startModelFetch(true);
}

void SettingsPage::startModelFetch(bool asr)
{
    if (m_fetchWorker.joinable()) {
        m_fetchWorker.request_stop();
        m_fetchWorker.join();
    }

    const std::string endpoint =
        asr ? (Rtext_input_get_text(m_asrEndpointInput)
                   ? Rtext_input_get_text(m_asrEndpointInput)
                   : "")
            : (Rtext_input_get_text(m_endpointInput)
                   ? Rtext_input_get_text(m_endpointInput)
                   : "");
    const std::string apiKey =
        asr ? (Rtext_input_get_text(m_asrApiKeyInput)
                   ? Rtext_input_get_text(m_asrApiKeyInput)
                   : "")
            : (Rtext_input_get_text(m_apiKeyInput)
                   ? Rtext_input_get_text(m_apiKeyInput)
                   : "");
    if (endpoint.empty()) {
        const char *err = "Endpoint is empty";
        Rlabel_set_text(m_statusLabel,
                        Rtr_format("settings.llm.fetch_failed", &err, 1));
        return;
    }

    m_fetchTargetAsr = asr;
    m_fetchProviderId.clear();
    if (asr) {
        const int idx = Rcombo_box_get_selected(m_asrCombo);
        if (idx >= 0 && idx < static_cast<int>(m_asrIds.size())) {
            m_fetchProviderId = m_asrIds[static_cast<size_t>(idx)];
        }
    }
    else {
        const int idx = Rcombo_box_get_selected(m_providerCombo);
        if (idx >= 0 && idx < static_cast<int>(m_providerIds.size())) {
            m_fetchProviderId = m_providerIds[static_cast<size_t>(idx)];
        }
    }
    const std::string url = deriveModelsUrl(endpoint);
    const Rid button = asr ? m_fetchAsrModelsBtn : m_fetchModelsBtn;
    if (button != R_INVALID_ID) {
        Rwidget_set_enabled(button, R_FALSE);
        Rbutton_set_text(button, Rtr("settings.llm.fetching"));
    }

    if (m_fetchTimer == R_INVALID_ID) {
        m_fetchTimer = Rtimer_create(
            0.1, R_TRUE,
            [](Rid, void *userData) {
                static_cast<SettingsPage *>(userData)->pollFetchModels();
            },
            this);
    }

    m_fetchWorker = std::jthread([this, url, apiKey, asr](std::stop_token) {
        core::HttpRequest req;
        req.url = url;
        req.timeout = std::chrono::milliseconds(15000);
        if (!apiKey.empty()) {
            if (asr) {
                req.headers["x-goog-api-key"] = apiKey;
            }
            else {
                req.headers["Authorization"] = "Bearer " + apiKey;
            }
        }

        core::CprHttpClient client;
        const auto resp = client.get(req);

        FetchModelsResult res;
        if (!resp.error.empty()) {
            res.ok = false;
            res.error = resp.error;
        }
        else if (resp.status < 200 || resp.status >= 300) {
            res.ok = false;
            res.error = "HTTP " + std::to_string(resp.status);
        }
        else {
            try {
                const auto json = nlohmann::json::parse(resp.body);
                if (asr && json.contains("models") &&
                    json.at("models").is_array())
                {
                    // Gemini returns names like "models/gemini-2.5-flash";
                    // the request wants the bare model id.
                    for (const auto &item : json.at("models")) {
                        if (!item.is_object()) {
                            continue;
                        }
                        auto name = item.value("name", std::string{});
                        if (name.starts_with("models/")) {
                            name.erase(0, 7);
                        }
                        if (!name.empty() &&
                            looksLikeSpeechModel(
                                name, item.value("displayName", std::string{}),
                                item.value("description", std::string{})))
                        {
                            res.models.push_back(std::move(name));
                        }
                    }
                }
                else if (json.contains("data") && json.at("data").is_array()) {
                    for (const auto &item : json.at("data")) {
                        if (item.is_object() && item.contains("id") &&
                            item.at("id").is_string())
                        {
                            res.models.push_back(
                                item.at("id").get<std::string>());
                        }
                    }
                }
                else if (json.contains("models") &&
                         json.at("models").is_array())
                {
                    for (const auto &item : json.at("models")) {
                        if (item.is_string()) {
                            res.models.push_back(item.get<std::string>());
                        }
                        else if (item.is_object() && item.contains("name") &&
                                 item.at("name").is_string())
                        {
                            res.models.push_back(
                                item.at("name").get<std::string>());
                        }
                    }
                }
                std::sort(res.models.begin(), res.models.end(),
                          [asr](const std::string &a, const std::string &b) {
                              if (asr) {
                                  const bool aTranscribe =
                                      a.find("transcribe") != std::string::npos;
                                  const bool bTranscribe =
                                      b.find("transcribe") != std::string::npos;
                                  if (aTranscribe != bTranscribe) {
                                      return aTranscribe;
                                  }
                              }
                              return a < b;
                          });
                res.ok = true;
            }
            catch (const std::exception &e) {
                res.ok = false;
                res.error = e.what();
            }
        }

        {
            std::lock_guard lock(m_fetchMutex);
            m_pendingModels = std::move(res);
        }
        Rwake_up();
    });
}

void SettingsPage::pollFetchModels()
{
    std::optional<FetchModelsResult> res;
    {
        std::lock_guard lock(m_fetchMutex);
        if (!m_pendingModels) {
            return;
        }
        res = std::move(m_pendingModels);
        m_pendingModels.reset();
    }

    stopFetchTimer();
    const bool asr = m_fetchTargetAsr;
    const Rid button = asr ? m_fetchAsrModelsBtn : m_fetchModelsBtn;
    if (button != R_INVALID_ID) {
        Rwidget_set_enabled(button, R_TRUE);
        Rbutton_set_text(button, Rtr("settings.llm.fetch_models"));
    }

    if (!res->ok) {
        const char *err = res->error.c_str();
        Rlabel_set_text(m_statusLabel,
                        Rtr_format("settings.llm.fetch_failed", &err, 1));
        return;
    }

    const Rid combo = asr ? m_asrModelCombo : m_modelCombo;
    const std::string current =
        Rcombo_box_get_text(combo) ? Rcombo_box_get_text(combo) : "";
    Rcombo_box_clear_items(combo);
    for (const auto &id : res->models) {
        Rcombo_box_add_item(combo, id.c_str());
    }
    if (!current.empty()) {
        Rcombo_box_set_text(combo, current.c_str());
    }
    else if (!res->models.empty()) {
        Rcombo_box_set_selected(combo, 0);
    }

    if (!res->models.empty() && !m_fetchProviderId.empty() && m_configStore) {
        auto doc = m_configStore->document();
        const char *groupKey = asr ? "asrPresets" : "llmPresets";
        if (doc.contains(groupKey) && doc.at(groupKey).is_object() &&
            doc.at(groupKey).contains(m_fetchProviderId) &&
            doc.at(groupKey).at(m_fetchProviderId).is_object())
        {
            auto &provider = doc.at(groupKey).at(m_fetchProviderId);
            const auto existingModels =
                provider.value("models", nlohmann::json::object());
            nlohmann::json modelsObj = nlohmann::json::object();
            for (const auto &id : res->models) {
                if (existingModels.is_object() && existingModels.contains(id) &&
                    existingModels.at(id).is_object())
                {
                    modelsObj[id] = existingModels.at(id);
                }
                else {
                    modelsObj[id] = {{"name", id}};
                }
            }
            provider["models"] = std::move(modelsObj);
            std::string saveError;
            if (!m_configStore->replaceDocument(std::move(doc), saveError)) {
                spdlog::warn("[settings] Failed to save fetched models for "
                             "'{}': {}",
                             m_fetchProviderId, saveError);
            }
            else if (!asr && m_onSaved) {
                m_onSaved();
            }
        }
    }

    const std::string countStr = std::to_string(res->models.size());
    const char *countArg = countStr.c_str();
    Rlabel_set_text(m_statusLabel,
                    Rtr_format("settings.llm.fetched", &countArg, 1));
}
} // namespace zenny::gui
