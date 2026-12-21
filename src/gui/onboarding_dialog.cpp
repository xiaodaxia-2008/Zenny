#include "onboarding_dialog.h"

#include "window_appearance.h"
#include "xml_loader.h"

#include "../core/app_data_dir.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstddef>

namespace zenny::gui
{
namespace
{
constexpr const char *kDefaultAsrId =
    "sense-voice-zh-en-ja-ko-yue-int8-2024-07-17";
constexpr const char *kDefaultAsrName = "SenseVoice";
constexpr const char *kDefaultAsrDirectory =
    "sherpa-onnx-sense-voice-zh-en-ja-ko-yue-int8-2024-07-17";
constexpr const char *kDefaultAsrUrl =
    "https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/"
    "sherpa-onnx-sense-voice-zh-en-ja-ko-yue-int8-2024-07-17.tar.bz2";

struct AsrSpec
{
    std::string id;
    std::string name;
    std::string url;
    std::string directory;
    std::vector<std::string> requiredFiles;
    bool online = false;
};

std::vector<std::string> presetFiles(const nlohmann::json &preset)
{
    std::vector<std::string> files;
    if (!preset.contains("files") || !preset.at("files").is_object()) {
        return files;
    }
    for (const auto &entry : preset.at("files").items()) {
        if (entry.value().is_string() &&
            !entry.value().get<std::string>().empty())
        {
            files.push_back(entry.value().get<std::string>());
        }
    }
    return files;
}

std::string trimmed(std::string value)
{
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

AsrSpec resolveAsrSpec(const nlohmann::json &document)
{
    const auto settings = document.value("settings", nlohmann::json::object());
    const auto presets = document.value("asrPresets", nlohmann::json::object());

    std::string id = settings.value("asrProviderId", std::string{});
    if (id.empty() || !presets.contains(id) || !presets.at(id).is_object()) {
        id = kDefaultAsrId;
    }

    AsrSpec spec;
    spec.id = id;
    spec.name = kDefaultAsrName;
    if (presets.contains(id) && presets.at(id).is_object()) {
        const auto &preset = presets.at(id);
        spec.name = preset.value("name", id);
        spec.online = preset.value("online", false);
        spec.url = preset.value("url", std::string{});
        spec.directory = preset.value("modelDirName", std::string{});
        spec.requiredFiles = presetFiles(preset);
    }
    if (!spec.online && (spec.directory.empty() || spec.requiredFiles.empty()))
    {
        spec.id = kDefaultAsrId;
        spec.name = kDefaultAsrName;
        spec.url = kDefaultAsrUrl;
        spec.directory = kDefaultAsrDirectory;
        spec.requiredFiles = {"model.int8.onnx", "tokens.txt"};
    }
    return spec;
}

bool hasModelFiles(const std::filesystem::path &modelsRoot,
                   const std::string &directory,
                   const std::vector<std::string> &requiredFiles)
{
    if (directory.empty()) {
        return false;
    }
    std::error_code ec;
    const auto dir = modelsRoot / std::filesystem::u8path(directory);
    if (!std::filesystem::is_directory(dir, ec)) {
        return false;
    }
    return std::all_of(requiredFiles.begin(), requiredFiles.end(),
                       [&](const std::string &file) {
                           return std::filesystem::exists(
                               dir / std::filesystem::u8path(file), ec);
                       });
}

bool isAsrInstalled(const AsrSpec &spec, const std::filesystem::path &root)
{
    std::error_code ec;
    // The service prefers the models shipped next to the executable and falls
    // back to the per-user directory; downloaded models land in the latter.
    return hasModelFiles(root / "models", spec.directory, spec.requiredFiles) ||
           hasModelFiles(zenny::core::appDataDir() / "models", spec.directory,
                         spec.requiredFiles) ||
           hasModelFiles(std::filesystem::current_path(ec) / "models",
                         spec.directory, spec.requiredFiles);
}
} // namespace

bool needsOnboarding(const core::ConfigStore &configStore,
                     const std::filesystem::path &root)
{
    const auto spec = resolveAsrSpec(configStore.document());
    return !spec.online && !isAsrInstalled(spec, root);
}

OnboardingDialog::OnboardingDialog(
    std::shared_ptr<core::ConfigStore> configStore, std::filesystem::path root,
    std::function<void(bool completed)> onFinished)
    : m_configStore(std::move(configStore)), m_root(std::move(root)),
      m_onFinished(std::move(onFinished))
{
}

OnboardingDialog::~OnboardingDialog()
{
    stopInstallTimer();
    m_installer.cancel();
    if (m_window != R_INVALID_ID) {
        Rwindow_destroy(m_window);
        m_window = R_INVALID_ID;
    }
}

void OnboardingDialog::show()
{
    if (m_window != R_INVALID_ID) {
        Rwindow_show(m_window);
        return;
    }
    buildUi();
    if (m_window != R_INVALID_ID) {
        Rwindow_show(m_window);
        Rwindow_focus(m_window);
    }
}

void OnboardingDialog::buildUi()
{
    m_window = loadXmlWindow("ui/onboarding.xml");
    if (m_window == R_INVALID_ID) {
        // Without the setup window there is nothing to block the application
        // on: let the main window start and show the regular settings instead.
        finish(true);
        return;
    }

    Rwindow_set_close_callback(
        m_window,
        [](Rid, void *userData) -> int {
            static_cast<OnboardingDialog *>(userData)->onWindowClosed();
            return R_TRUE;
        },
        this);
    Rwindow_set_title(m_window, Rtr("onboarding.title"));
    setAppWindowIcon(m_window);

    m_asrStatusLabel = Rwidget_find(m_window, "onbAsrStatus");
    m_progressBar = Rwidget_find(m_window, "onbAsrProgress");
    m_downloadBtn = Rwidget_find(m_window, "onbDownloadAsrBtn");
    m_providerCombo = Rwidget_find(m_window, "onbProviderCombo");
    m_endpointInput = Rwidget_find(m_window, "onbEndpointInput");
    m_apiKeyInput = Rwidget_find(m_window, "onbApiKeyInput");
    m_errorLabel = Rwidget_find(m_window, "onbErrorLabel");
    m_finishBtn = Rwidget_find(m_window, "onbFinishBtn");
    const Rid quitBtn = Rwidget_find(m_window, "onbQuitBtn");

    if (m_downloadBtn != R_INVALID_ID) {
        Rbutton_set_clicked_callback(
            m_downloadBtn,
            [](Rid, void *userData) {
                static_cast<OnboardingDialog *>(userData)->startAsrDownload();
            },
            this);
    }
    if (m_finishBtn != R_INVALID_ID) {
        Rbutton_set_clicked_callback(
            m_finishBtn,
            [](Rid, void *userData) {
                static_cast<OnboardingDialog *>(userData)->onFinish();
            },
            this);
    }
    if (quitBtn != R_INVALID_ID) {
        Rbutton_set_clicked_callback(
            quitBtn,
            [](Rid, void *userData) {
                static_cast<OnboardingDialog *>(userData)->onCancel();
            },
            this);
    }

    if (m_configStore && m_providerCombo != R_INVALID_ID) {
        const auto document = m_configStore->document();
        const auto presets =
            document.value("llmPresets", nlohmann::json::object());
        const auto settings =
            document.value("settings", nlohmann::json::object());
        const auto currentProvider =
            settings.value("llmProviderId", std::string{});

        int selected = 0;
        if (presets.is_object()) {
            int index = 0;
            for (auto it = presets.begin(); it != presets.end(); ++it, ++index)
            {
                const auto &id = it.key();
                const auto &preset = it.value();
                const std::string name =
                    preset.is_object() ? preset.value("name", id) : id;
                m_providerIds.push_back(id);
                if (preset.is_object()) {
                    m_providerEndpoints[id] =
                        preset.value("endpoint", std::string{});
                    m_providerKeys[id] = preset.value("apiKey", std::string{});
                }
                Rcombo_box_add_item(m_providerCombo, name.c_str());
                if (id == currentProvider) {
                    selected = index;
                }
            }
        }

        if (!m_providerIds.empty()) {
            m_currentProvider = selected;
            Rcombo_box_set_selected(m_providerCombo, selected);
            const auto &selectedId =
                m_providerIds[static_cast<std::size_t>(selected)];
            if (m_endpointInput != R_INVALID_ID) {
                const auto endpoint = m_providerEndpoints.find(selectedId);
                Rtext_input_set_text(m_endpointInput,
                                     endpoint != m_providerEndpoints.end()
                                         ? endpoint->second.c_str()
                                         : "");
            }
            if (m_apiKeyInput != R_INVALID_ID) {
                const auto key = m_providerKeys.find(selectedId);
                Rtext_input_set_text(m_apiKeyInput, key != m_providerKeys.end()
                                                        ? key->second.c_str()
                                                        : "");
            }
            Rcombo_box_set_changed_callback(
                m_providerCombo,
                [](Rid, int index, void *userData) {
                    static_cast<OnboardingDialog *>(userData)
                        ->onProviderChanged(index);
                },
                this);
        }
    }

    refreshAsrStatus();
}

void OnboardingDialog::refreshAsrStatus()
{
    const auto document =
        m_configStore ? m_configStore->document() : nlohmann::json::object();
    const auto spec = resolveAsrSpec(document);
    const bool installed = isAsrInstalled(spec, m_root);

    if (m_asrStatusLabel != R_INVALID_ID) {
        Rlabel_set_text(m_asrStatusLabel,
                        Rtr(installed ? "settings.speech.installed"
                                      : "settings.speech.not_installed"));
    }
    if (m_downloadBtn != R_INVALID_ID) {
        const char *args[1] = {spec.name.c_str()};
        Rbutton_set_text(m_downloadBtn,
                         Rtr_format("onboarding.download_model", args, 1));
        Rwidget_set_enabled(m_downloadBtn, installed ? R_FALSE : R_TRUE);
    }
    if (m_progressBar != R_INVALID_ID) {
        Rprogress_bar_set_value(m_progressBar, installed ? 1.0F : 0.0F);
    }
    if (m_finishBtn != R_INVALID_ID) {
        Rwidget_set_enabled(m_finishBtn, installed ? R_TRUE : R_FALSE);
    }
}

void OnboardingDialog::startAsrDownload()
{
    if (!m_configStore || m_installer.status().running) {
        return;
    }
    const auto spec = resolveAsrSpec(m_configStore->document());

    core::ModelInstallRequest request;
    request.id = spec.id;
    request.url = spec.url;
    request.directory = spec.directory;
    request.modelsRoot = zenny::core::appDataDir() / "models";
    request.requiredFiles = spec.requiredFiles;

    if (auto result = m_installer.start(std::move(request)); !result) {
        const char *error = result.error().c_str();
        if (m_asrStatusLabel != R_INVALID_ID) {
            Rlabel_set_text(
                m_asrStatusLabel,
                Rtr_format("settings.speech.download_failed", &error, 1));
        }
        return;
    }

    if (m_errorLabel != R_INVALID_ID) {
        Rlabel_set_text(m_errorLabel, "");
    }
    if (m_progressBar != R_INVALID_ID) {
        Rprogress_bar_set_value(m_progressBar, 0.0F);
    }
    if (m_downloadBtn != R_INVALID_ID) {
        Rwidget_set_enabled(m_downloadBtn, R_FALSE);
    }
    if (m_finishBtn != R_INVALID_ID) {
        Rwidget_set_enabled(m_finishBtn, R_FALSE);
    }
    if (m_timer == R_INVALID_ID) {
        m_timer = Rtimer_create(
            0.2, R_TRUE,
            [](Rid, void *userData) {
                static_cast<OnboardingDialog *>(userData)
                    ->pollInstallProgress();
            },
            this);
    }
    pollInstallProgress();
}

void OnboardingDialog::stopInstallTimer()
{
    if (m_timer != R_INVALID_ID) {
        Rtimer_destroy(m_timer);
        m_timer = R_INVALID_ID;
    }
}

void OnboardingDialog::pollInstallProgress()
{
    const auto status = m_installer.status();
    if (status.running) {
        if (status.phase == "extracting") {
            if (m_asrStatusLabel != R_INVALID_ID) {
                Rlabel_set_text(m_asrStatusLabel,
                                Rtr("settings.speech.extracting"));
            }
        }
        else {
            const float fraction =
                status.total > 0
                    ? static_cast<float>(static_cast<double>(status.received) /
                                         static_cast<double>(status.total))
                    : 0.0F;
            if (m_progressBar != R_INVALID_ID) {
                Rprogress_bar_set_value(m_progressBar,
                                        std::clamp(fraction, 0.0F, 1.0F));
            }
            if (m_asrStatusLabel != R_INVALID_ID) {
                const int percent = static_cast<int>(fraction * 100.0F);
                const std::string percentText = std::to_string(percent);
                const std::string receivedMb =
                    std::to_string(status.received / (1024ULL * 1024ULL));
                const std::string totalMb =
                    std::to_string(status.total / (1024ULL * 1024ULL));
                const char *args[3] = {percentText.c_str(), receivedMb.c_str(),
                                       totalMb.c_str()};
                Rlabel_set_text(
                    m_asrStatusLabel,
                    Rtr_format("settings.speech.downloading", args, 3));
            }
        }
        return;
    }

    stopInstallTimer();
    if (!status.error.empty()) {
        const char *error = status.error.c_str();
        if (m_asrStatusLabel != R_INVALID_ID) {
            Rlabel_set_text(
                m_asrStatusLabel,
                Rtr_format("settings.speech.download_failed", &error, 1));
        }
        if (m_progressBar != R_INVALID_ID) {
            Rprogress_bar_set_value(m_progressBar, 0.0F);
        }
        if (m_downloadBtn != R_INVALID_ID) {
            Rwidget_set_enabled(m_downloadBtn, R_TRUE);
        }
        return;
    }
    refreshAsrStatus();
}

void OnboardingDialog::onProviderChanged(int index)
{
    if (index < 0 || index >= static_cast<int>(m_providerIds.size())) {
        return;
    }
    if (m_currentProvider >= 0 &&
        m_currentProvider < static_cast<int>(m_providerIds.size()))
    {
        const auto &previousId =
            m_providerIds[static_cast<std::size_t>(m_currentProvider)];
        if (m_endpointInput != R_INVALID_ID) {
            const char *text = Rtext_input_get_text(m_endpointInput);
            m_providerEndpoints[previousId] = text ? text : "";
        }
        if (m_apiKeyInput != R_INVALID_ID) {
            const char *text = Rtext_input_get_text(m_apiKeyInput);
            m_providerKeys[previousId] = text ? text : "";
        }
    }
    m_currentProvider = index;
    const auto &id = m_providerIds[static_cast<std::size_t>(index)];
    if (m_endpointInput != R_INVALID_ID) {
        const auto endpoint = m_providerEndpoints.find(id);
        Rtext_input_set_text(m_endpointInput,
                             endpoint != m_providerEndpoints.end()
                                 ? endpoint->second.c_str()
                                 : "");
    }
    if (m_apiKeyInput != R_INVALID_ID) {
        const auto key = m_providerKeys.find(id);
        Rtext_input_set_text(m_apiKeyInput, key != m_providerKeys.end()
                                                ? key->second.c_str()
                                                : "");
    }
}

void OnboardingDialog::onFinish()
{
    if (m_finished) {
        return;
    }
    if (!m_configStore) {
        finish(true);
        return;
    }
    if (m_errorLabel != R_INVALID_ID) {
        Rlabel_set_text(m_errorLabel, "");
    }

    const int selected = m_providerCombo != R_INVALID_ID
                             ? Rcombo_box_get_selected(m_providerCombo)
                             : -1;
    if (selected >= 0 && selected < static_cast<int>(m_providerIds.size())) {
        const auto &id = m_providerIds[static_cast<std::size_t>(selected)];
        if (m_endpointInput != R_INVALID_ID) {
            const char *text = Rtext_input_get_text(m_endpointInput);
            m_providerEndpoints[id] = trimmed(text ? text : "");
        }
        if (m_apiKeyInput != R_INVALID_ID) {
            const char *text = Rtext_input_get_text(m_apiKeyInput);
            m_providerKeys[id] = trimmed(text ? text : "");
        }
        const auto endpoint = m_providerEndpoints[id];
        if (id == "custom" && endpoint.empty()) {
            showError("onboarding.error_endpoint");
            return;
        }
        if (!endpoint.empty() && !endpoint.starts_with("http://") &&
            !endpoint.starts_with("https://"))
        {
            showError("onboarding.error_endpoint");
            return;
        }
    }

    auto document = m_configStore->document();
    if (!document.contains("llmPresets") ||
        !document.at("llmPresets").is_object())
    {
        document["llmPresets"] = nlohmann::json::object();
    }
    for (const auto &[id, endpoint] : m_providerEndpoints) {
        if (endpoint.empty() || !document["llmPresets"].contains(id) ||
            !document["llmPresets"][id].is_object())
        {
            continue;
        }
        auto &provider = document["llmPresets"][id];
        if (provider.value("endpoint", std::string{}) != endpoint) {
            provider["endpoint"] = endpoint;
        }
    }
    for (const auto &[id, key] : m_providerKeys) {
        if (key.empty() || !document["llmPresets"].contains(id) ||
            !document["llmPresets"][id].is_object())
        {
            continue;
        }
        auto &provider = document["llmPresets"][id];
        if (provider.value("apiKey", std::string{}) != key) {
            provider["apiKey"] = key;
        }
    }
    if (selected >= 0 && selected < static_cast<int>(m_providerIds.size())) {
        document["settings"]["llmProviderId"] =
            m_providerIds[static_cast<std::size_t>(selected)];
    }

    std::string error;
    if (!m_configStore->replaceDocument(std::move(document), error)) {
        spdlog::error("[onboarding] failed to save configuration: {}", error);
        if (m_errorLabel != R_INVALID_ID) {
            const char *message = error.c_str();
            Rlabel_set_text(m_errorLabel,
                            Rtr_format("onboarding.error_save", &message, 1));
        }
        return;
    }
    finish(true);
}

void OnboardingDialog::onCancel()
{
    finish(false);
}

void OnboardingDialog::onWindowClosed()
{
    // Raven destroys the window once the callback returns true.
    m_window = R_INVALID_ID;
    finish(false);
}

void OnboardingDialog::showError(const char *key)
{
    if (m_errorLabel != R_INVALID_ID) {
        Rlabel_set_text(m_errorLabel, Rtr(key));
    }
}

void OnboardingDialog::finish(bool completed)
{
    if (m_finished) {
        return;
    }
    m_finished = true;
    stopInstallTimer();
    if (m_window != R_INVALID_ID) {
        Rwindow_hide(m_window);
    }
    if (m_onFinished) {
        m_onFinished(completed);
    }
}
} // namespace zenny::gui
