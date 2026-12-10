#include "settings_page.h"
#include "theme_manager.h"
#include "xml_loader.h"

#include "../core/app_data_dir.h"
#include "../core/http_client.h"

#include <algorithm>
#include <array>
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
    if (endpoint.ends_with(kChatSuffix)) {
        endpoint.resize(endpoint.size() - kChatSuffix.size());
        return endpoint + "/models";
    }
    if (endpoint.ends_with(kCompSuffix)) {
        endpoint.resize(endpoint.size() - kCompSuffix.size());
        return endpoint + "/models";
    }
    if (endpoint.ends_with("/models")) {
        return endpoint;
    }
    return endpoint + "/models";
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
    Raction_unbind("settings.record_trigger");
    Raction_unbind("settings.record_revision");
    Raction_unbind("settings.record_mode");
    Raction_unbind("settings.fetch_models");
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

    for (const char *cardName :
         {"themeCard", "modeCard", "keywordsCard", "llmCard", "speechCard",
          "overlayCard", "aboutCard"})
    {
        if (Rid card = Rwidget_find(m_root, cardName); card != R_INVALID_ID) {
            m_sectionCards.push_back(card);
        }
    }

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
    m_modeHotkeyInput = Rwidget_find(m_root, "modeHotkeyInput");
    m_recordModeBtn = Rwidget_find(m_root, "recordModeBtn");

    m_keywordsEnabledCheck = Rwidget_find(m_root, "keywordsEnabledCheck");
    m_stopAsrKeywordInput = Rwidget_find(m_root, "stopAsrKeywordInput");
    m_stopLlmKeywordInput = Rwidget_find(m_root, "stopLlmKeywordInput");
    m_stopOcrLlmKeywordInput = Rwidget_find(m_root, "stopOcrLlmKeywordInput");
    m_sendKeywordInput = Rwidget_find(m_root, "sendKeywordInput");

    m_providerCombo = Rwidget_find(m_root, "providerCombo");
    Rcombo_box_set_changed_callback(
        m_providerCombo,
        [](Rid, int index, void *userData) {
            static_cast<SettingsPage *>(userData)->onProviderSelected(index);
        },
        this);
    m_modelCombo = Rwidget_find(m_root, "modelCombo");
    m_fetchModelsBtn = Rwidget_find(m_root, "fetchModelsBtn");
    m_endpointInput = Rwidget_find(m_root, "endpointInput");
    m_apiKeyInput = Rwidget_find(m_root, "apiKeyInput");

    m_asrCombo = Rwidget_find(m_root, "asrCombo");
    Rcombo_box_set_changed_callback(
        m_asrCombo,
        [](Rid, int, void *userData) {
            static_cast<SettingsPage *>(userData)->updateModelInstallStatus();
        },
        this);
    m_asrInstallStatus = Rwidget_find(m_root, "asrInstallStatus");
    m_mutedLabels.push_back(m_asrInstallStatus);
    m_downloadAsrBtn = Rwidget_find(m_root, "downloadAsrBtn");

    m_ttsProviderCombo = Rwidget_find(m_root, "ttsProviderCombo");
    populateTtsProviderCombo();
    m_ttsEdgeVoiceCombo = Rwidget_find(m_root, "ttsEdgeVoiceCombo");
    populateEdgeVoiceCombo();
    m_ttsMeloStatus = Rwidget_find(m_root, "ttsMeloStatus");
    m_mutedLabels.push_back(m_ttsMeloStatus);
    m_downloadMeloBtn = Rwidget_find(m_root, "downloadMeloBtn");

    m_opacitySlider = Rwidget_find(m_root, "opacitySlider");
    Rslider_set_changed_callback(
        m_opacitySlider,
        [](Rid, float value, void *userData) {
            static_cast<SettingsPage *>(userData)->updateOpacityLabel(value);
        },
        this);
    m_opacityValueLabel = Rwidget_find(m_root, "opacityValueLabel");
    m_useClipboardCheck = Rwidget_find(m_root, "useClipboardCheck");
    m_copyClipboardCheck = Rwidget_find(m_root, "copyClipboardCheck");
    m_startMinimizedCheck = Rwidget_find(m_root, "startMinimizedCheck");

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
        "settings.record_mode",
        [](Rid, const char *, void *userData) {
            auto *self = static_cast<SettingsPage *>(userData);
            self->startHotkeyRecord(self->m_modeHotkeyInput,
                                    self->m_recordModeBtn);
        },
        this);
    Raction_bind(
        "settings.fetch_models",
        [](Rid, const char *, void *userData) {
            static_cast<SettingsPage *>(userData)->fetchModels();
        },
        this);

    refreshTheme();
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
        m_modeHotkeyInput,
        settings.value("modeSwitchHotkey", std::string{}).c_str());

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

    Rcheckbox_set_checked(m_useClipboardCheck,
                          settings.value("useClipboard", false) ? R_TRUE
                                                                : R_FALSE);
    Rcheckbox_set_checked(m_copyClipboardCheck,
                          settings.value("copyToClipboard", false) ? R_TRUE
                                                                   : R_FALSE);
    Rcheckbox_set_checked(m_startMinimizedCheck,
                          settings.value("startMinimized", false) ? R_TRUE
                                                                  : R_FALSE);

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
    Rtext_input_set_text(m_endpointInput,
                         provider.value("endpoint", std::string{}).c_str());
    Rtext_input_set_text(m_apiKeyInput,
                         provider.value("apiKey", std::string{}).c_str());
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
        {"modeSwitchHotkey", Rtext_input_get_text(m_modeHotkeyInput)
                                 ? Rtext_input_get_text(m_modeHotkeyInput)
                                 : ""},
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
        {"overlayOpacity",
         std::round(Rslider_get_value(m_opacitySlider) * 100.0) / 100.0},
        {"useClipboard", Rcheckbox_is_checked(m_useClipboardCheck) == R_TRUE},
        {"copyToClipboard",
         Rcheckbox_is_checked(m_copyClipboardCheck) == R_TRUE},
        {"startMinimized",
         Rcheckbox_is_checked(m_startMinimizedCheck) == R_TRUE},
    };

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
    if (!endpoint.empty() && !model.empty()) {
        if (auto res = m_configStore->updateLlmProvider(
                core::LlmProviderUpdate{endpoint, model, apiKey});
            !res)
        {
            const char *err = res.error().c_str();
            Rlabel_set_text(m_statusLabel,
                            Rtr_format("settings.llm_failed", &err, 1));
            return;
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
    populateModeCombo();
    populateLanguageCombo();
    populateTtsProviderCombo();
    updateModelInstallStatus();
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
    if (asrIdx >= 0 && asrIdx < static_cast<int>(m_asrIds.size())) {
        const auto asrPresets =
            doc.value("asrPresets", nlohmann::json::object());
        const auto &asrId = m_asrIds[static_cast<size_t>(asrIdx)];
        if (asrPresets.contains(asrId) && asrPresets.at(asrId).is_object()) {
            const auto &preset = asrPresets.at(asrId);
            const auto dir = preset.value("modelDirName", std::string{});
            std::vector<std::string> files;
            if (preset.contains("files") && preset.at("files").is_object()) {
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
    Rid targetLabel = (m_activeInstallTarget == "melo") ? m_ttsMeloStatus
                                                        : m_asrInstallStatus;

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
        return;
    }
    updateModelInstallStatus();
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
    if (m_fetchWorker.joinable()) {
        m_fetchWorker.request_stop();
        m_fetchWorker.join();
    }

    const std::string endpoint = Rtext_input_get_text(m_endpointInput)
                                     ? Rtext_input_get_text(m_endpointInput)
                                     : "";
    const std::string apiKey = Rtext_input_get_text(m_apiKeyInput)
                                   ? Rtext_input_get_text(m_apiKeyInput)
                                   : "";
    if (endpoint.empty()) {
        const char *err = "Endpoint is empty";
        Rlabel_set_text(m_statusLabel,
                        Rtr_format("settings.llm.fetch_failed", &err, 1));
        return;
    }

    const std::string url = deriveModelsUrl(endpoint);
    Rwidget_set_enabled(m_fetchModelsBtn, R_FALSE);
    Rbutton_set_text(m_fetchModelsBtn, Rtr("settings.llm.fetching"));

    if (m_fetchTimer == R_INVALID_ID) {
        m_fetchTimer = Rtimer_create(
            0.1, R_TRUE,
            [](Rid, void *userData) {
                static_cast<SettingsPage *>(userData)->pollFetchModels();
            },
            this);
    }

    m_fetchWorker = std::jthread([this, url, apiKey](std::stop_token) {
        core::HttpRequest req;
        req.url = url;
        req.timeout = std::chrono::milliseconds(15000);
        if (!apiKey.empty()) {
            req.headers["Authorization"] = "Bearer " + apiKey;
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
                if (json.contains("data") && json.at("data").is_array()) {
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
                std::sort(res.models.begin(), res.models.end());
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
    Rwidget_set_enabled(m_fetchModelsBtn, R_TRUE);
    Rbutton_set_text(m_fetchModelsBtn, Rtr("settings.llm.fetch_models"));

    if (!res->ok) {
        const char *err = res->error.c_str();
        Rlabel_set_text(m_statusLabel,
                        Rtr_format("settings.llm.fetch_failed", &err, 1));
        return;
    }

    const std::string current = Rcombo_box_get_text(m_modelCombo)
                                    ? Rcombo_box_get_text(m_modelCombo)
                                    : "";
    Rcombo_box_clear_items(m_modelCombo);
    for (const auto &id : res->models) {
        Rcombo_box_add_item(m_modelCombo, id.c_str());
    }
    if (!current.empty()) {
        Rcombo_box_set_text(m_modelCombo, current.c_str());
    }
    else if (!res->models.empty()) {
        Rcombo_box_set_selected(m_modelCombo, 0);
    }

    const std::string countStr = std::to_string(res->models.size());
    const char *countArg = countStr.c_str();
    Rlabel_set_text(m_statusLabel,
                    Rtr_format("settings.llm.fetched", &countArg, 1));
}
} // namespace zenny::gui
