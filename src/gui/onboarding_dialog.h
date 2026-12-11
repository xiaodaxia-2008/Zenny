#pragma once

#include "../core/config_store.h"
#include "../core/model_installer.h"

#include <Raven.h>

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace zenny::gui
{
// True when the speech recognition model selected in the configuration is
// missing, so the first-run setup has to be shown.
bool needsOnboarding(const core::ConfigStore &configStore,
                     const std::filesystem::path &root);

class OnboardingDialog final
{
public:
    OnboardingDialog(std::shared_ptr<core::ConfigStore> configStore,
                     std::filesystem::path root,
                     std::function<void(bool completed)> onFinished);
    ~OnboardingDialog();

    void show();

private:
    void buildUi();
    void refreshAsrStatus();
    void startAsrDownload();
    void pollInstallProgress();
    void stopInstallTimer();
    void onProviderChanged(int index);
    void onFinish();
    void onCancel();
    void onWindowClosed();
    void showError(const char *key);
    void finish(bool completed);

    std::shared_ptr<core::ConfigStore> m_configStore;
    std::filesystem::path m_root;
    std::function<void(bool completed)> m_onFinished;

    core::ModelInstaller m_installer;
    Rid m_timer = R_INVALID_ID;

    Rid m_window = R_INVALID_ID;
    Rid m_asrStatusLabel = R_INVALID_ID;
    Rid m_progressBar = R_INVALID_ID;
    Rid m_downloadBtn = R_INVALID_ID;
    Rid m_providerCombo = R_INVALID_ID;
    Rid m_endpointInput = R_INVALID_ID;
    Rid m_apiKeyInput = R_INVALID_ID;
    Rid m_errorLabel = R_INVALID_ID;
    Rid m_finishBtn = R_INVALID_ID;

    std::vector<std::string> m_providerIds;
    std::map<std::string, std::string> m_providerEndpoints;
    std::map<std::string, std::string> m_providerKeys;
    int m_currentProvider = -1;
    bool m_finished = false;
};
} // namespace zenny::gui
