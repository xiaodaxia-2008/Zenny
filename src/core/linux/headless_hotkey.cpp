#include "../desktop_hotkey.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <sstream>
#include <thread>
#include <xcb/xcb.h>

namespace zenny::core
{
namespace
{
std::uint32_t keySymbol(const std::string &key)
{
    if (key.size() == 1 && std::isalnum(static_cast<unsigned char>(key[0]))) {
        return static_cast<unsigned char>(
            std::tolower(static_cast<unsigned char>(key[0])));
    }
    if (key.size() > 1 && key[0] == 'F') {
        int value = 0;
        const auto [end, ec] =
            std::from_chars(key.data() + 1, key.data() + key.size(), value);
        if (ec == std::errc{} && end == key.data() + key.size() && value >= 1 &&
            value <= 24)
        {
            return 0xffbe + value - 1;
        }
    }
    constexpr std::array keys{
        std::pair{"SPACE", 0x20},       std::pair{"空格", 0x20},
        std::pair{"ENTER", 0xff0d},     std::pair{"RETURN", 0xff0d},
        std::pair{"回车", 0xff0d},      std::pair{"TAB", 0xff09},
        std::pair{"制表符", 0xff09},    std::pair{"ESC", 0xff1b},
        std::pair{"ESCAPE", 0xff1b},    std::pair{"退出", 0xff1b},
        std::pair{"BACKSPACE", 0xff08}, std::pair{"退格", 0xff08},
        std::pair{"DELETE", 0xffff},    std::pair{"删除", 0xffff},
        std::pair{"INSERT", 0xff63},    std::pair{"插入", 0xff63},
        std::pair{"HOME", 0xff50},      std::pair{"END", 0xff57},
        std::pair{"PAGEUP", 0xff55},    std::pair{"PAGEDOWN", 0xff56},
        std::pair{"LEFT", 0xff51},      std::pair{"左", 0xff51},
        std::pair{"UP", 0xff52},        std::pair{"上", 0xff52},
        std::pair{"RIGHT", 0xff53},     std::pair{"右", 0xff53},
        std::pair{"DOWN", 0xff54},      std::pair{"下", 0xff54}};
    for (auto [name, value] : keys) {
        if (key == name) {
            return value;
        }
    }
    return 0;
}
} // namespace

class X11Hotkey final : public DesktopHotkey
{
    xcb_connection_t *connection = nullptr;
    xcb_window_t root = 0;
    xcb_keycode_t key = 0;
    std::atomic_bool running = false;
    std::thread thread;

public:
    ~X11Hotkey() override
    {
        stop();
    }

    std::expected<void, std::string>
    start(const std::string &shortcut, std::function<void()> callback) override
    {
        stop();
        if (!callback || shortcut.empty() || shortcut.back() == '+') {
            return std::unexpected("hotkey requires a key and callback");
        }
        std::uint16_t modifiers = 0;
        std::uint32_t symbol = 0;
        std::istringstream input(shortcut);
        std::string part;
        while (std::getline(input, part, '+')) {
            part.erase(
                std::remove_if(part.begin(), part.end(),
                               [](unsigned char c) { return std::isspace(c); }),
                part.end());
            std::transform(part.begin(), part.end(), part.begin(),
                           [](unsigned char c) {
                               return static_cast<char>(std::toupper(c));
                           });
            if (part == "CTRL" || part == "CONTROL") {
                modifiers |= XCB_MOD_MASK_CONTROL;
            }
            else if (part == "ALT") {
                modifiers |= XCB_MOD_MASK_1;
            }
            else if (part == "SHIFT") {
                modifiers |= XCB_MOD_MASK_SHIFT;
            }
            else if (part == "WIN" || part == "META" || part == "SUPER") {
                modifiers |= XCB_MOD_MASK_4;
            }
            else {
                const auto candidate = keySymbol(part);
                if (!candidate || symbol) {
                    return std::unexpected("unsupported hotkey: " + shortcut);
                }
                symbol = candidate;
            }
        }
        if (!symbol) {
            return std::unexpected("hotkey requires a non-modifier key");
        }
        int screenNumber = 0;
        connection = xcb_connect(nullptr, &screenNumber);
        if (!connection || xcb_connection_has_error(connection)) {
            stop();
            return std::unexpected("cannot open X11 display for hotkey");
        }
        const auto *setup = xcb_get_setup(connection);
        auto screens = xcb_setup_roots_iterator(setup);
        for (int i = 0; i < screenNumber && screens.rem; ++i) {
            xcb_screen_next(&screens);
        }
        if (!screens.rem) {
            stop();
            return std::unexpected("cannot find X11 screen");
        }
        root = screens.data->root;
        const auto count = setup->max_keycode - setup->min_keycode + 1;
        auto *mapping = xcb_get_keyboard_mapping_reply(
            connection,
            xcb_get_keyboard_mapping(connection, setup->min_keycode, count),
            nullptr);
        if (!mapping) {
            stop();
            return std::unexpected("cannot read X11 keyboard mapping");
        }
        const auto *symbols = xcb_get_keyboard_mapping_keysyms(mapping);
        for (int i = 0; i < count && !key; ++i) {
            for (int j = 0; j < mapping->keysyms_per_keycode; ++j) {
                if (symbols[i * mapping->keysyms_per_keycode + j] == symbol) {
                    key = static_cast<xcb_keycode_t>(setup->min_keycode + i);
                    break;
                }
            }
        }
        std::free(mapping);
        if (!key) {
            stop();
            return std::unexpected("key is absent from X11 keyboard mapping");
        }
        for (const int locks :
             std::array<int, 4>{0, XCB_MOD_MASK_LOCK, XCB_MOD_MASK_2,
                                XCB_MOD_MASK_LOCK | XCB_MOD_MASK_2})
        {
            const auto cookie = xcb_grab_key_checked(
                connection, false, root, modifiers | locks, key,
                XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
            if (auto *error = xcb_request_check(connection, cookie)) {
                std::free(error);
                stop();
                return std::unexpected("failed to register X11 hotkey");
            }
        }
        xcb_flush(connection);
        running = true;
        thread = std::thread([this, callback = std::move(callback)] {
            bool pressed = false;
            while (running && !xcb_connection_has_error(connection)) {
                while (auto *event = xcb_poll_for_event(connection)) {
                    const auto type = event->response_type & 0x7f;
                    if (type == XCB_KEY_PRESS || type == XCB_KEY_RELEASE) {
                        const auto *keyEvent =
                            reinterpret_cast<xcb_key_press_event_t *>(event);
                        if (keyEvent->detail == key && type == XCB_KEY_PRESS &&
                            !pressed)
                        {
                            pressed = true;
                            callback();
                        }
                        else if (keyEvent->detail == key &&
                                 type == XCB_KEY_RELEASE)
                        {
                            pressed = false;
                        }
                    }
                    std::free(event);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        });
        return {};
    }

    void stop() override
    {
        running = false;
        if (thread.joinable()) {
            thread.join();
        }
        if (connection) {
            if (key && root) {
                xcb_ungrab_key(connection, key, root, XCB_MOD_MASK_ANY);
            }
            xcb_disconnect(connection);
        }
        connection = nullptr;
        root = 0;
        key = 0;
    }
};

std::unique_ptr<DesktopHotkey> createDesktopHotkey()
{
    return std::make_unique<X11Hotkey>();
}
} // namespace zenny::core
