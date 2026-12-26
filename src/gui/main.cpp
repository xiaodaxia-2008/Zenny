#include "chat_page.h"
#include "clipboard.h"
#include "history_page.h"
#include "log_capture.h"
#include "log_page.h"
#include "onboarding_dialog.h"
#include "raven_overlays.h"
#include "recording_editor.h"
#include "settings_page.h"
#include "single_instance.h"
#include "theme_manager.h"
#include "tools_page.h"
#include "tray_controller.h"
#include "window_activation.h"
#include "window_appearance.h"
#include "xml_loader.h"

#include "../core/app_data_dir.h"
#include "../core/config_store.h"
#include "../core/executable_path.h"
#include "../core/service_runtime.h"
#include "../core/video_preview_renderer.h"

#include <Raven.h>
#include <spdlog/spdlog.h>

#include <atomic>
#include <cmath>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace
{
void copyClipboardTask(void *data)
{
    std::unique_ptr<std::string> text(static_cast<std::string *>(data));
    zenny::gui::setClipboardText(*text);
}

struct OpenRecordingEditorTask
{
    std::vector<std::unique_ptr<zenny::gui::RecordingEditor>> *editors =
        nullptr;
    std::shared_ptr<zenny::core::ServiceSubtitleContext> *subtitleContext =
        nullptr;
    std::shared_ptr<zenny::core::ConfigStore> *configStore = nullptr;
    std::filesystem::path path;
    bool chinese = false;
};

void showRecordingEditor(
    std::vector<std::unique_ptr<zenny::gui::RecordingEditor>> &editors,
    const std::shared_ptr<zenny::core::ServiceSubtitleContext> &subtitleContext,
    const std::shared_ptr<zenny::core::ConfigStore> &configStore,
    std::filesystem::path path, bool chinese)
{
    auto editor = std::make_unique<zenny::gui::RecordingEditor>(
        std::move(path), subtitleContext, configStore, chinese);
    editor->show();
    editors.push_back(std::move(editor));
}

void openRecordingEditorTask(void *data)
{
    std::unique_ptr<OpenRecordingEditorTask> task(
        static_cast<OpenRecordingEditorTask *>(data));
    if (!task || !task->editors || !task->subtitleContext || !task->configStore)
    {
        return;
    }
    showRecordingEditor(*task->editors, *task->subtitleContext,
                        *task->configStore, std::move(task->path),
                        task->chinese);
}

std::filesystem::path detectAppRoot()
{
    std::error_code ec;
    const auto hasRootMarkers = [&](const std::filesystem::path &candidate) {
        return std::filesystem::is_regular_file(
                   candidate / "resources/misc/config.json", ec) ||
               std::filesystem::is_directory(candidate / "models", ec);
    };

    const auto cwd = std::filesystem::current_path(ec);
    if (hasRootMarkers(cwd)) {
        return cwd;
    }
    if (const auto executable = zenny::core::executablePath()) {
        const auto dir = executable->parent_path();
        if (hasRootMarkers(dir)) {
            return dir;
        }
        if (hasRootMarkers(dir.parent_path() / "share/zenvox")) {
            return dir.parent_path() / "share/zenvox";
        }
    }
    return cwd;
}

std::shared_ptr<zenny::core::ConfigStore>
loadConfigStore(const std::filesystem::path &root)
{
    const auto userPath = zenny::core::appDataDir() / "config.json";
    const auto defaultsPath = root / "resources/misc/config.json";
    std::error_code ec;

    std::shared_ptr<zenny::core::ConfigStore> store;
    if (std::filesystem::is_regular_file(defaultsPath, ec)) {
        store =
            std::make_shared<zenny::core::ConfigStore>(defaultsPath, userPath);
    }
    else {
        // The shipped defaults are also embedded in the executable, so a run
        // without the resources folder (e.g. straight from the build tree)
        // still gets the preset ASR/LLM/OCR providers instead of an empty
        // configuration.
        nlohmann::json defaults = nlohmann::json::object();
        const auto embedded = zenny::gui::embeddedResource("misc/config.json");
        if (!embedded.empty()) {
            try {
                defaults =
                    nlohmann::json::parse(embedded.begin(), embedded.end());
            }
            catch (const std::exception &error) {
                spdlog::error("[config] failed to parse embedded defaults: {}",
                              error.what());
            }
        }
        else {
            spdlog::error("[config] defaults not found at {}, and no embedded "
                          "copy is available",
                          defaultsPath.string());
        }
        store = std::make_shared<zenny::core::ConfigStore>(std::move(defaults),
                                                           userPath);
    }

    std::string error;
    if (!store->load(error)) {
        spdlog::error("[config] failed to load configuration: {}", error);
    }
    return store;
}

struct NavState
{
    Rid switcher = R_INVALID_ID;
    Rid chatButton = R_INVALID_ID;
    Rid historyButton = R_INVALID_ID;
    Rid logButton = R_INVALID_ID;
    Rid aboutButton = R_INVALID_ID;
    Rid toolsButton = R_INVALID_ID;
    Rid settingsButton = R_INVALID_ID;
    Rid settingsArrow = R_INVALID_ID;
    Rid settingsSubNav = R_INVALID_ID;
    std::array<Rid, 5> settingsSubButtons{};
    int currentPage = 0;
    int activeSettingsCategory = 0;
    bool settingsExpanded = false;
    zenny::gui::HistoryPage *historyPage = nullptr;
    zenny::gui::LogPage *logPage = nullptr;
    zenny::gui::SettingsPage *settingsPage = nullptr;

    void updateSubNavUi() const
    {
        if (settingsSubNav != R_INVALID_ID) {
            Rwidget_set_visibility(settingsSubNav,
                                   settingsExpanded ? R_VISIBLE : R_COLLAPSED);
        }
        if (settingsArrow != R_INVALID_ID) {
            Rlabel_set_text(settingsArrow, settingsExpanded ? "▾" : "▸");
        }
        for (int i = 0; i < static_cast<int>(settingsSubButtons.size()); ++i) {
            if (settingsSubButtons[static_cast<size_t>(i)] != R_INVALID_ID) {
                Rbutton_set_style(
                    settingsSubButtons[static_cast<size_t>(i)],
                    (currentPage == 3 && activeSettingsCategory == i)
                        ? R_BUTTON_PRIMARY
                        : R_BUTTON_FLAT);
            }
        }
    }

    void selectPage(int index)
    {
        currentPage = index;
        if (index != 3) {
            settingsExpanded = false;
        }
        Rswitcher_set_index(switcher, index);
        Rbutton_set_style(chatButton,
                          index == 0 ? R_BUTTON_PRIMARY : R_BUTTON_FLAT);
        Rbutton_set_style(historyButton,
                          index == 1 ? R_BUTTON_PRIMARY : R_BUTTON_FLAT);
        Rbutton_set_style(logButton,
                          index == 2 ? R_BUTTON_PRIMARY : R_BUTTON_FLAT);
        Rbutton_set_style(toolsButton,
                          index == 4 ? R_BUTTON_PRIMARY : R_BUTTON_FLAT);
        const bool isAbout = (index == 3 && activeSettingsCategory == 5);
        Rbutton_set_style(settingsButton, (index == 3 && !isAbout)
                                              ? R_BUTTON_PRIMARY
                                              : R_BUTTON_FLAT);
        if (aboutButton != R_INVALID_ID) {
            Rbutton_set_style(aboutButton,
                              isAbout ? R_BUTTON_PRIMARY : R_BUTTON_FLAT);
        }
        if (index == 1 && historyPage) {
            historyPage->reload();
        }
        else if (index == 2 && logPage) {
            logPage->refreshIfDirty();
        }
        else if (index == 3 && settingsPage) {
            settingsPage->loadFromStore();
            settingsPage->selectCategory(activeSettingsCategory);
        }
        updateSubNavUi();
    }

    void toggleOrOpenSettings()
    {
        if (currentPage != 3 || activeSettingsCategory == 5) {
            if (activeSettingsCategory == 5) {
                activeSettingsCategory = 0;
            }
            settingsExpanded = true;
            selectPage(3);
        }
        else {
            settingsExpanded = !settingsExpanded;
            updateSubNavUi();
        }
    }

    void selectSettingsCategory(int categoryIndex)
    {
        activeSettingsCategory = categoryIndex;
        settingsExpanded = (categoryIndex < 5);
        if (currentPage != 3) {
            selectPage(3);
        }
        else {
            if (settingsPage) {
                settingsPage->selectCategory(categoryIndex);
            }
            Rbutton_set_style(settingsButton, categoryIndex < 5
                                                  ? R_BUTTON_PRIMARY
                                                  : R_BUTTON_FLAT);
            if (aboutButton != R_INVALID_ID) {
                Rbutton_set_style(aboutButton, categoryIndex == 5
                                                   ? R_BUTTON_PRIMARY
                                                   : R_BUTTON_FLAT);
            }
            updateSubNavUi();
        }
    }
};
} // namespace

int main()
{
    zenny::gui::SingleInstance instance;
    if (instance.state() == zenny::gui::SingleInstance::State::Existing) {
        return 0;
    }
    if (instance.state() == zenny::gui::SingleInstance::State::Error) {
        return 1;
    }
    zenny::gui::configureAppIdentity();
    Rapp_set_id("com.myshawn.zenvox");
    zenny::gui::prepareVulkanPreview();
    RInitDesc desc{};
    desc.backend = R_BACKEND_VULKAN;
    desc.app_name = "ZenVox";
    if (!Rinit_ex(&desc)) {
        desc.backend = R_BACKEND_DEFAULT;
        if (!Rinit_ex(&desc)) {
            return 1;
        }
    }

    zenny::gui::registerEmbeddedResources();
    Rlocale_load_csv("i18n/strings.csv");

    const auto themePrefsPath = zenny::core::appDataDir() / "gui_theme.txt";
    const auto uiScalePrefsPath = zenny::core::appDataDir() / "gui_scale.txt";
    const float initialUiScale = zenny::gui::loadSavedUiScale(uiScalePrefsPath);
    Rset_ui_scale(initialUiScale);
    const int savedThemeIndex = zenny::gui::loadSavedThemeIndex(themePrefsPath);
    // With no saved choice (or a Liquid Glass one), the Liquid Glass variant
    // matches the dark or light mode of the system.
    const int initialThemeIndex = zenny::gui::resolveStartupTheme(
        savedThemeIndex, zenny::gui::systemPrefersDark());
    zenny::gui::applyTheme(initialThemeIndex);

    const auto root = detectAppRoot();
    auto logCapture = std::make_shared<zenny::gui::LogCapture>(
        zenny::core::appDataDir() / "zenvox-gui.log");
    auto configStore = loadConfigStore(root);
    const auto historyPath = zenny::core::appDataDir() / "history.db";
    const auto settingsDoc =
        configStore->document().value("settings", nlohmann::json::object());
    const bool startMinimized = settingsDoc.value("startMinimized", false);
    const auto initialLang =
        settingsDoc.value("language", std::string{"system"});
    zenny::gui::applyAppLanguage(initialLang);
    std::mutex activeLangMutex;
    std::string activeLang = []() {
        const char *lang = Rlocale_get_language();
        return lang ? std::string(lang) : std::string{};
    }();

    // First launch, or a missing speech model: the setup dialog comes first so
    // the user downloads the required model and can configure an LLM key and
    // endpoint.
    std::error_code configError;
    const bool firstRun = !std::filesystem::is_regular_file(
        zenny::core::appDataDir() / "config.json", configError);
    if (firstRun || zenny::gui::needsOnboarding(*configStore, root)) {
        bool done = false;
        bool completed = false;
        {
            zenny::gui::OnboardingDialog onboarding(configStore, root,
                                                    [&](bool result) {
                                                        done = true;
                                                        completed = result;
                                                    });
            onboarding.show();
            while (!done && instance.sessionAlive() && Rwait_frame(0.2)) {
                std::string activationToken;
                if (instance.takeActivation(activationToken)) {
                    onboarding.show();
                }
            }
        }
        if (!completed) {
            Rshutdown();
            return 0;
        }
    }

    Rid window = zenny::gui::loadXmlWindow("ui/main_window.xml");
    if (window == R_INVALID_ID) {
        Rshutdown();
        return 1;
    }
    Rwindow_set_title(window, Rtr("app.name"));
    Rwindow_set_min_size(window, 760, 520);
    zenny::gui::setAppWindowIcon(window);
    if (startMinimized) {
        Rwindow_hide(window);
    }

    zenny::gui::TrayController tray(window);
    zenny::gui::ChatPage *chatPageRef = nullptr;
    auto notifyMainWindowHidden = [&chatPageRef](bool hidden) {
        if (chatPageRef) {
            chatPageRef->setMainWindowHidden(hidden);
        }
    };
    Rwindow_set_close_callback(
        window,
        [](Rid w, void *userData) -> int {
            Rwindow_hide(w);
            auto *cb =
                static_cast<decltype(notifyMainWindowHidden) *>(userData);
            if (cb) {
                (*cb)(true);
            }
            return R_FALSE;
        },
        &notifyMainWindowHidden);

    Rid sidebarBorder = Rwidget_find(window, "sidebarBorder");
    Rid headerBorder = Rwidget_find(window, "headerBorder");
    Rid windowSurface = Rwidget_find(window, "windowSurface");
    if (Rid headerBar = Rwidget_find(window, "mainHeaderBar");
        headerBar != R_INVALID_ID)
    {
        Rheader_bar_set_background(headerBar, R_FALSE);
    }
    Rid brandSub = Rwidget_find(window, "brandSub");
    zenny::gui::applyTheme(initialThemeIndex, sidebarBorder, headerBorder,
                           windowSurface);
    zenny::gui::configureMainWindowShape(window);
    zenny::gui::styleMutedLabel(brandSub);

    NavState nav;
    nav.chatButton = Rwidget_find(window, "navChat");
    nav.historyButton = Rwidget_find(window, "navHistory");
    nav.logButton = Rwidget_find(window, "navLog");
    nav.aboutButton = Rwidget_find(window, "navAbout");
    nav.toolsButton = Rwidget_find(window, "navTools");
    nav.settingsButton = Rwidget_find(window, "navSettings");
    nav.settingsArrow = Rwidget_find(window, "navSettingsArrow");
    nav.settingsSubNav = Rwidget_find(window, "settingsSubNav");
    nav.settingsSubButtons = {
        Rwidget_find(window, "navSettingsAi"),
        Rwidget_find(window, "navSettingsMcp"),
        Rwidget_find(window, "navSettingsSpeech"),
        Rwidget_find(window, "navSettingsDesktop"),
        Rwidget_find(window, "navSettingsGeneral"),
    };
    nav.switcher = Rwidget_find(window, "mainSwitcher");

    auto subtitleContext =
        std::make_shared<zenny::core::ServiceSubtitleContext>();
    auto chatVoiceContext =
        std::make_shared<zenny::core::ServiceChatVoiceContext>();
    std::vector<std::unique_ptr<zenny::gui::RecordingEditor>> recordingEditors;
    std::unique_ptr<zenny::gui::ToolsPage> toolsPage;
    std::unique_ptr<zenny::gui::SettingsPage> settingsPage;
    std::unique_ptr<zenny::gui::LogPage> logPage;
    auto chatPage = std::make_unique<zenny::gui::ChatPage>(
        configStore, historyPath,
        [&] {
            if (settingsPage) {
                settingsPage->loadFromStore();
            }
        },
        window, chatVoiceContext);
    chatPageRef = chatPage.get();
    chatPage->setMainWindowHidden(startMinimized);
    chatPage->setVoiceCallStateCallback(
        [&tray](bool active) { tray.setVoiceCallActive(active); });
    chatPage->setRestoreWindowCallback([&] {
        nav.selectPage(0);
        Rwindow_focus(window);
        zenny::gui::activateWindow(window, {});
        chatPage->setMainWindowHidden(false);
    });
    tray.setVisibilityCallbacks(
        [&chatPage] { chatPage->setMainWindowHidden(false); },
        [&chatPage] { chatPage->setMainWindowHidden(true); });
    tray.setStopVoiceCallCallback([&chatPage] { chatPage->stopVoiceCall(); });
    auto historyPage = std::make_unique<zenny::gui::HistoryPage>(historyPath);
    logPage = std::make_unique<zenny::gui::LogPage>(logCapture);
    settingsPage = std::make_unique<zenny::gui::SettingsPage>(
        configStore, [&] { chatPage->refreshModelStatus(); }, initialThemeIndex,
        [&](int themeIndex) {
            zenny::gui::applyTheme(themeIndex, sidebarBorder, headerBorder,
                                   windowSurface);
            zenny::gui::configureMainWindowShape(window);
            zenny::gui::saveThemeIndex(themePrefsPath, themeIndex);
            zenny::gui::styleMutedLabel(brandSub);
            if (chatPage) {
                chatPage->refreshTheme();
            }
            if (historyPage) {
                historyPage->refreshTheme();
            }
            if (logPage) {
                logPage->refreshTheme();
            }
            if (toolsPage) {
                toolsPage->refreshTheme();
            }
            for (auto &editor : recordingEditors) {
                if (editor) {
                    editor->refreshTheme();
                }
            }
        },
        [&] {
            {
                std::lock_guard lock(activeLangMutex);
                const char *lang = Rlocale_get_language();
                activeLang = lang ? std::string(lang) : std::string{};
            }
            Rwindow_set_title(window, Rtr("app.name"));
            chatPage->refreshLocale();
            historyPage->reload();
            tray.refreshLocale();
        });
    nav.historyPage = historyPage.get();
    nav.logPage = logPage.get();
    nav.settingsPage = settingsPage.get();

    struct UiScaleState
    {
        float scale = 1.0f;
        std::filesystem::path prefsPath;
        zenny::gui::SettingsPage *settingsPage = nullptr;

        void apply(float nextScale, bool syncSlider)
        {
            const float clamped = zenny::gui::clampUiScale(nextScale);
            if (std::abs(clamped - scale) < 0.001f) {
                return;
            }
            scale = clamped;
            Rset_ui_scale(scale);
            zenny::gui::saveUiScale(prefsPath, scale);
            if (syncSlider && settingsPage) {
                settingsPage->setUiScaleValue(scale);
            }
        }
    };

    UiScaleState uiScaleState{initialUiScale, uiScalePrefsPath,
                              settingsPage.get()};
    settingsPage->setUiScaleValue(initialUiScale);
    settingsPage->setUiScaleCallback([&uiScaleState](float nextScale) {
        uiScaleState.apply(nextScale, false);
    });
    Rwindow_set_event_hook(
        window,
        [](Rid, const REvent *event, void *userData) -> int {
            if (!event || event->type != R_EVENT_KEY_DOWN || event->repeat) {
                return R_FALSE;
            }
            const bool hasCtrl =
                (event->modifiers & (R_MOD_CTRL | R_MOD_SUPER)) != 0;
            const bool hasAlt = (event->modifiers & R_MOD_ALT) != 0;
            if (!hasCtrl || hasAlt) {
                return R_FALSE;
            }
            auto *state = static_cast<UiScaleState *>(userData);
            if (event->key == R_KEY_EQUAL || event->key == R_KEY_KP_ADD) {
                state->apply(state->scale + 0.10f, true);
                return R_TRUE;
            }
            if (event->key == R_KEY_MINUS || event->key == R_KEY_KP_SUBTRACT) {
                state->apply(state->scale - 0.10f, true);
                return R_TRUE;
            }
            if (event->key == R_KEY_0 || event->key == R_KEY_KP_0) {
                state->apply(1.0f, true);
                return R_TRUE;
            }
            return R_FALSE;
        },
        &uiScaleState);
    toolsPage = std::make_unique<zenny::gui::ToolsPage>([&] {
        bool chinese = false;
        {
            std::lock_guard lock(activeLangMutex);
            chinese = activeLang.rfind("zh", 0) == 0;
        }
        showRecordingEditor(recordingEditors, subtitleContext, configStore,
                            std::filesystem::path{}, chinese);
    });

    Rwidget_add_child(nav.switcher, chatPage->rootWidget());
    Rwidget_add_child(nav.switcher, historyPage->rootWidget());
    Rwidget_add_child(nav.switcher, logPage->rootWidget());
    Rwidget_add_child(nav.switcher, settingsPage->rootWidget());
    Rwidget_add_child(nav.switcher, toolsPage->rootWidget());

    nav.selectPage(0);
    nav.updateSubNavUi();

    Raction_bind(
        "nav.chat",
        [](Rid, const char *, void *userData) {
            static_cast<NavState *>(userData)->selectPage(0);
        },
        &nav);
    Raction_bind(
        "nav.history",
        [](Rid, const char *, void *userData) {
            static_cast<NavState *>(userData)->selectPage(1);
        },
        &nav);
    Raction_bind(
        "nav.log",
        [](Rid, const char *, void *userData) {
            static_cast<NavState *>(userData)->selectPage(2);
        },
        &nav);
    Raction_bind(
        "nav.tools",
        [](Rid, const char *, void *userData) {
            static_cast<NavState *>(userData)->selectPage(4);
        },
        &nav);
    Raction_bind(
        "nav.settings",
        [](Rid, const char *, void *userData) {
            static_cast<NavState *>(userData)->toggleOrOpenSettings();
        },
        &nav);
    Raction_bind(
        "nav.about",
        [](Rid, const char *, void *userData) {
            static_cast<NavState *>(userData)->selectSettingsCategory(5);
        },
        &nav);
    Raction_bind(
        "app.quit", [](Rid, const char *, void *) { Rquit(0); }, nullptr);
    static constexpr std::array<const char *, 5> kSettingsNavActions = {
        "nav.settings.llm",     "nav.settings.mcp",     "nav.settings.speech",
        "nav.settings.desktop", "nav.settings.general",
    };
    for (int i = 0; i < static_cast<int>(kSettingsNavActions.size()); ++i) {
        Raction_bind(
            kSettingsNavActions[static_cast<size_t>(i)],
            [](Rid, const char *actionId, void *userData) {
                auto *state = static_cast<NavState *>(userData);
                for (int idx = 0;
                     idx < static_cast<int>(kSettingsNavActions.size()); ++idx)
                {
                    if (actionId &&
                        std::string_view(actionId) ==
                            kSettingsNavActions[static_cast<size_t>(idx)])
                    {
                        state->selectSettingsCategory(idx);
                        break;
                    }
                }
            },
            &nav);
    }

    // Background voice/ASR/OCR/hotkey service (uses native non-activating
    // multi-monitor VoiceOverlay)
    std::atomic_bool historyDirty = false;
    std::atomic_bool configDirty = false;
    std::atomic_bool screenshotAskAiPending = false;
    std::mutex screenshotAskAiMutex;
    std::string screenshotAskAiBase64;

    zenny::core::ServiceOptions serviceOptions;
    serviceOptions.root = root;
    serviceOptions.configStore = configStore;
    serviceOptions.historyFile = historyPath;
    serviceOptions.version = ZENNY_GUI_VERSION;
    serviceOptions.disableSystemTray = true;
    serviceOptions.createScreenshotOverlay = []() {
        return zenny::gui::createRavenScreenshotOverlay();
    };
    serviceOptions.createRecordingOverlay = []() {
        return zenny::gui::createRavenRecordingOverlay();
    };
    serviceOptions.createVoiceOverlay = []() {
        return zenny::gui::createRavenVoiceOverlay();
    };
    serviceOptions.copyTextToClipboard = [](std::string text) {
        Rtask_post(copyClipboardTask, new std::string(std::move(text)));
    };
    serviceOptions.resolveLanguage = [&]() -> std::string {
        std::lock_guard lock(activeLangMutex);
        return activeLang;
    };
    serviceOptions.onTranscription = [&](const std::string &) {
        historyDirty.store(true);
        Rwake_up();
    };
    serviceOptions.onConfigChanged = [&] {
        configDirty.store(true);
        Rwake_up();
    };
    serviceOptions.onScreenshotAskAi = [&](std::string base64Png) {
        {
            std::lock_guard lock(screenshotAskAiMutex);
            screenshotAskAiBase64 = std::move(base64Png);
        }
        screenshotAskAiPending.store(true);
        Rwake_up();
    };
    serviceOptions.subtitleContext = subtitleContext;
    serviceOptions.chatVoiceContext = chatVoiceContext;
    serviceOptions.onRecordingFinished = [&](std::filesystem::path path) {
        bool chinese = false;
        {
            std::lock_guard lock(activeLangMutex);
            chinese = activeLang.rfind("zh", 0) == 0;
        }
        auto *task =
            new OpenRecordingEditorTask{&recordingEditors, &subtitleContext,
                                        &configStore, std::move(path), chinese};
        Rtask_post(&openRecordingEditorTask, task);
    };

    zenny::core::ServiceRuntime serviceRuntime;
    const auto serviceStarted = serviceRuntime.start(std::move(serviceOptions));
    (void)serviceStarted;

    // Wayland reports the initial toplevel state after the window is first
    // configured. Reapply the shape once that state has settled; otherwise
    // an early maximized-state reading can leave a normal window square.
    int mainWindowShapeSyncFrames = 2;
    while (Rwait_frame(0.2)) {
        if (!instance.sessionAlive()) {
            break;
        }
        if (mainWindowShapeSyncFrames > 0 && --mainWindowShapeSyncFrames == 0) {
            zenny::gui::configureMainWindowShape(window);
        }
        std::string activationToken;
        if (instance.takeActivation(activationToken)) {
            zenny::gui::activateWindow(window, activationToken);
            chatPage->setMainWindowHidden(false);
        }
        chatPage->pollPendingReplies();
        logPage->refreshIfDirty();
        if (historyDirty.exchange(false)) {
            historyPage->reload();
        }
        if (configDirty.exchange(false)) {
            settingsPage->loadFromStore();
            chatPage->refreshModelStatus();
        }
        if (screenshotAskAiPending.exchange(false)) {
            std::string base64;
            {
                std::lock_guard lock(screenshotAskAiMutex);
                base64 = std::move(screenshotAskAiBase64);
            }
            nav.selectPage(0);
            Rwindow_show(window);
            zenny::gui::activateWindow(window, {});
            chatPage->setMainWindowHidden(false);
            chatPage->attachScreenshot(std::move(base64));
        }
    }

    serviceRuntime.stop();
    recordingEditors.clear();
    settingsPage.reset();
    logPage.reset();
    historyPage.reset();
    chatPageRef = nullptr;
    chatPage.reset();
    Rshutdown();
    return 0;
}
