#include "../desktop_hotkey.h"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <condition_variable>
#include <future>
#include <mutex>
#include <sstream>
#include <thread>
#include <windows.h>

namespace zenny::core
{
namespace
{
struct SingleKeyState
{
    UINT key;
    bool pressed;
    std::function<void()> callback;
};

thread_local SingleKeyState *singleKeyState = nullptr;

LRESULT CALLBACK keyboardHook(int code, WPARAM message, LPARAM data)
{
    if (code == HC_ACTION && singleKeyState) {
        const auto &event = *reinterpret_cast<const KBDLLHOOKSTRUCT *>(data);
        if (!(event.flags & LLKHF_INJECTED) &&
            event.vkCode == singleKeyState->key)
        {
            if (message == WM_KEYUP || message == WM_SYSKEYUP) {
                singleKeyState->pressed = false;
            }
            else if ((message == WM_KEYDOWN || message == WM_SYSKEYDOWN) &&
                     !singleKeyState->pressed)
            {
                singleKeyState->pressed = true;
                PostThreadMessageW(GetCurrentThreadId(), WM_APP, 0, 0);
            }
        }
    }
    return CallNextHookEx(nullptr, code, message, data);
}

UINT singleKey(const std::string &name)
{
    if (name == "LEFTCTRL") {
        return VK_LCONTROL;
    }
    if (name == "RIGHTCTRL") {
        return VK_RCONTROL;
    }
    if (name == "LEFTALT") {
        return VK_LMENU;
    }
    if (name == "RIGHTALT") {
        return VK_RMENU;
    }
    if (name == "LEFTSHIFT") {
        return VK_LSHIFT;
    }
    if (name == "RIGHTSHIFT") {
        return VK_RSHIFT;
    }
    if (name == "LEFTWIN") {
        return VK_LWIN;
    }
    if (name == "RIGHTWIN") {
        return VK_RWIN;
    }
    return 0;
}

UINT shortcutKey(const std::string &name)
{
    if (name.size() == 1 && std::isalnum(static_cast<unsigned char>(name[0]))) {
        return static_cast<UINT>(name[0]);
    }
    if (name.size() >= 2 && name[0] == 'F') {
        int number = 0;
        const auto [end, error] =
            std::from_chars(name.data() + 1, name.data() + name.size(), number);
        if (error == std::errc{} && end == name.data() + name.size() &&
            number >= 1 && number <= 24)
        {
            return VK_F1 + number - 1;
        }
    }
    if (name == "SPACE" || name == "空格") {
        return VK_SPACE;
    }
    if (name == "ENTER" || name == "RETURN" || name == "回车") {
        return VK_RETURN;
    }
    if (name == "TAB" || name == "制表符") {
        return VK_TAB;
    }
    if (name == "ESC" || name == "ESCAPE" || name == "退出") {
        return VK_ESCAPE;
    }
    if (name == "BACKSPACE" || name == "退格") {
        return VK_BACK;
    }
    if (name == "DELETE" || name == "DEL" || name == "删除") {
        return VK_DELETE;
    }
    if (name == "INSERT" || name == "INS" || name == "插入") {
        return VK_INSERT;
    }
    if (name == "HOME") {
        return VK_HOME;
    }
    if (name == "END") {
        return VK_END;
    }
    if (name == "PAGEUP" || name == "PGUP") {
        return VK_PRIOR;
    }
    if (name == "PAGEDOWN" || name == "PGDOWN") {
        return VK_NEXT;
    }
    if (name == "LEFT" || name == "左") {
        return VK_LEFT;
    }
    if (name == "RIGHT" || name == "右") {
        return VK_RIGHT;
    }
    if (name == "UP" || name == "上") {
        return VK_UP;
    }
    if (name == "DOWN" || name == "下") {
        return VK_DOWN;
    }
    return 0;
}
} // namespace

class WindowsHotkey final : public DesktopHotkey
{
    std::thread m_thread;
    DWORD m_id = 0;

public:
    ~WindowsHotkey() override
    {
        stop();
    }

    std::expected<void, std::string>
    start(const std::string &shortcut, std::function<void()> callback) override
    {
        stop();
        std::string canonical = canonicalSingleKeyName(shortcut);
        std::transform(
            canonical.begin(), canonical.end(), canonical.begin(),
            [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        if (const auto single = singleKey(canonical)) {
            std::promise<DWORD> ready;
            auto future = ready.get_future();
            m_thread = std::thread([single, callback = std::move(callback),
                                    ready = std::move(ready)]() mutable {
                MSG msg;
                PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
                SingleKeyState state{single,
                                     (GetAsyncKeyState(single) & 0x8000) != 0,
                                     std::move(callback)};
                singleKeyState = &state;
                HHOOK hook = SetWindowsHookExW(WH_KEYBOARD_LL, keyboardHook,
                                               GetModuleHandleW(nullptr), 0);
                ready.set_value(hook ? GetCurrentThreadId() : 0);
                if (hook) {
                    std::mutex mutex;
                    std::condition_variable condition;
                    std::size_t pending = 0;
                    bool stopping = false;
                    std::thread worker([&] {
                        std::unique_lock lock(mutex);
                        while (true) {
                            condition.wait(lock,
                                           [&] { return stopping || pending; });
                            if (stopping) {
                                return;
                            }
                            --pending;
                            lock.unlock();
                            state.callback();
                            lock.lock();
                        }
                    });
                    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                        if (msg.message == WM_APP) {
                            {
                                std::lock_guard lock(mutex);
                                ++pending;
                            }
                            condition.notify_one();
                        }
                    }
                    UnhookWindowsHookEx(hook);
                    {
                        std::lock_guard lock(mutex);
                        stopping = true;
                    }
                    condition.notify_one();
                    worker.join();
                }
                singleKeyState = nullptr;
            });
            m_id = future.get();
            if (!m_id) {
                m_thread.join();
                return std::unexpected("failed to register global hotkey");
            }
            return {};
        }
        UINT mods = MOD_NOREPEAT, key = 0;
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
                mods |= MOD_CONTROL;
            }
            else if (part == "ALT") {
                mods |= MOD_ALT;
            }
            else if (part == "SHIFT") {
                mods |= MOD_SHIFT;
            }
            else if (part == "WIN" || part == "META") {
                mods |= MOD_WIN;
            }
            else {
                const auto candidate = shortcutKey(part);
                if (!candidate || key) {
                    return std::unexpected("unsupported hotkey: " + shortcut);
                }
                key = candidate;
            }
        }
        if (!key || shortcut.empty() || shortcut.back() == '+') {
            return std::unexpected("hotkey requires a key");
        }
        std::promise<DWORD> ready;
        auto future = ready.get_future();
        m_thread = std::thread([mods, key, callback = std::move(callback),
                                ready = std::move(ready)]() mutable {
            MSG msg;
            PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
            if (!RegisterHotKey(nullptr, 1, mods, key)) {
                ready.set_value(0);
                return;
            }
            ready.set_value(GetCurrentThreadId());
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                if (msg.message == WM_HOTKEY && msg.wParam == 1) {
                    callback();
                }
            }
            UnregisterHotKey(nullptr, 1);
        });
        m_id = future.get();
        if (!m_id) {
            m_thread.join();
            return std::unexpected("failed to register global hotkey");
        }
        return {};
    }

    void stop() override
    {
        if (m_thread.joinable()) {
            PostThreadMessageW(m_id, WM_QUIT, 0, 0);
            m_thread.join();
        }
        m_id = 0;
    }
};

std::unique_ptr<DesktopHotkey> createDesktopHotkey()
{
    return std::make_unique<WindowsHotkey>();
}
} // namespace zenny::core
