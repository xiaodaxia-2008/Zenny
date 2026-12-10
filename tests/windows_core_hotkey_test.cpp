#include "core/config_store.h"
#include "core/desktop_hotkey.h"
#include "core/platform_services.h"
#include "core/service_runtime.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <string>
#include <thread>
#include <windows.h>

class TestCapture final : public zenny::core::AudioCapture
{
public:
    explicit TestCapture(std::atomic_bool &active) : m_active(active)
    {
    }

    std::error_code start(int, int, Samples samples) override
    {
        const std::int16_t audio[] = {123, -456};
        samples(audio);
        m_active = true;
        return {};
    }

    void stop() override
    {
        m_active = false;
    }

private:
    std::atomic_bool &m_active;
};

bool sendShortcut(WORD key = VK_F24)
{
    INPUT events[8]{};
    const WORD keys[] = {VK_CONTROL, VK_MENU, VK_SHIFT, key};
    for (int i = 0; i < 4; ++i) {
        events[i].type = INPUT_KEYBOARD;
        events[i].ki.wVk = keys[i];
        events[4 + i].type = INPUT_KEYBOARD;
        events[4 + i].ki.wVk = keys[3 - i];
        events[4 + i].ki.dwFlags = KEYEVENTF_KEYUP;
    }
    return SendInput(8, events, sizeof(INPUT)) == 8;
}

int main(int argc, char **argv)
{
    auto hotkey = zenny::core::createDesktopHotkey();
    if (!hotkey) {
        return 1;
    }
    if (!hotkey->start("LeftCtrl", [] {})) {
        return 77;
    }
    hotkey->stop();
    hotkey->stop();
    if (!hotkey->start("RightShift", [] {})) {
        return 1;
    }
    hotkey->stop();
    const auto invalid = hotkey->start("not-a-hotkey", [] {});
    if (invalid || invalid.error().empty()) {
        return 1;
    }
    if (hotkey->start("Ctrl+A+B", [] {}) || hotkey->start("Ctrl+F25", [] {}) ||
        hotkey->start("Ctrl+A+", [] {}))
    {
        return 1;
    }
    std::promise<void> pressed;
    auto fired = pressed.get_future();
    if (!hotkey->start("Ctrl+Alt+Shift+F24",
                       [&pressed] { pressed.set_value(); }))
    {
        return 77;
    }
    if (std::getenv("ZENNY_TEST_HOTKEY_INPUT")) {
        if (!sendShortcut() || fired.wait_for(std::chrono::seconds(5)) !=
                                   std::future_status::ready)
        {
            hotkey->stop();
            return 1;
        }
    }
    hotkey->stop();
    if (std::getenv("ZENNY_TEST_HOTKEY_INPUT")) {
        if (argc != 2) {
            return 1;
        }
        const auto root = std::filesystem::path(argv[1]);
        const auto file =
            std::filesystem::temp_directory_path() /
            ("zenny-hotkey-" + std::to_string(GetCurrentProcessId()) + ".json");
        auto store = std::make_shared<zenny::core::ConfigStore>(
            root / "resources/misc/config.json", file);
        std::string error;
        if (!store->load(error) ||
            !store->applyPatch({{"triggerHotkey", "Ctrl+Alt+Shift+F24"},
                                {"modeSwitchHotkey", "Ctrl+Alt+Shift+F23"},
                                {"activeMode", "asr_only"}},
                               error))
        {
            return 1;
        }
        std::atomic_bool capturing = false;
        std::promise<std::string> inserted;
        auto result = inserted.get_future();
        zenny::core::ServiceOptions options;
        options.root = root;
        options.port = 0;
        options.configStore = store;
        options.historyFile =
            file.parent_path() / (file.stem().string() + ".db");
        options.createAudioCapture = [&] {
            return std::make_unique<TestCapture>(capturing);
        };
        options.transcribeAudio = [](std::span<const std::uint8_t>,
                                     std::stop_token)
            -> std::expected<zenny::core::ServiceTranscription, std::string> {
            return zenny::core::ServiceTranscription{"hotkey transcript", 0,
                                                     ""};
        };
        options.insertText =
            [&](std::string_view text) -> std::expected<void, std::string> {
            inserted.set_value(std::string(text));
            return {};
        };
        zenny::core::ServiceRuntime runtime;
        if (!runtime.start(options) || !sendShortcut()) {
            return 1;
        }
        for (int i = 0; i < 100 && !capturing; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        const bool started = capturing;
        const bool sent = sendShortcut();
        const bool complete = result.wait_for(std::chrono::seconds(5)) ==
                              std::future_status::ready;
        const bool correct = complete && result.get() == "hotkey transcript";
        const bool modeSent = sendShortcut(VK_F23);
        for (int i = 0;
             i < 100 && store->state().at("activeMode") == "asr_only"; ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        const bool modeChanged = store->state().at("activeMode") == "asr_llm";
        runtime.stop();
        std::error_code ignored;
        std::filesystem::remove(file, ignored);
        std::filesystem::remove(*options.historyFile, ignored);
        if (!started || !sent || !correct || !modeSent || !modeChanged) {
            return 1;
        }
    }
    return 0;
}
