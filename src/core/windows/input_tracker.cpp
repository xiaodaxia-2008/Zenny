#include "../input_tracker.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <expected>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace zenny::core
{
namespace
{
std::string keyName(UINT vk)
{
    if (vk >= 'A' && vk <= 'Z') {
        return std::string(1, static_cast<char>(vk));
    }
    if (vk >= '0' && vk <= '9') {
        return std::string(1, static_cast<char>(vk));
    }
    if (vk >= VK_F1 && vk <= VK_F12) {
        return "F" + std::to_string(vk - VK_F1 + 1);
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        return "Num" + std::to_string(vk - VK_NUMPAD0);
    }
    switch (vk) {
    case VK_SPACE:
        return "Space";
    case VK_RETURN:
        return "Enter";
    case VK_ESCAPE:
        return "Esc";
    case VK_TAB:
        return "Tab";
    case VK_BACK:
        return "Backspace";
    case VK_DELETE:
        return "Delete";
    case VK_INSERT:
        return "Insert";
    case VK_HOME:
        return "Home";
    case VK_END:
        return "End";
    case VK_PRIOR:
        return "PageUp";
    case VK_NEXT:
        return "PageDown";
    case VK_UP:
        return "Up";
    case VK_DOWN:
        return "Down";
    case VK_LEFT:
        return "Left";
    case VK_RIGHT:
        return "Right";
    case VK_OEM_COMMA:
        return ",";
    case VK_OEM_PERIOD:
        return ".";
    case VK_OEM_1:
        return ";";
    case VK_OEM_2:
        return "/";
    case VK_OEM_3:
        return "`";
    case VK_OEM_4:
        return "[";
    case VK_OEM_5:
        return "\\";
    case VK_OEM_6:
        return "]";
    case VK_OEM_7:
        return "'";
    case VK_OEM_MINUS:
        return "-";
    case VK_OEM_PLUS:
        return "=";
    case VK_MULTIPLY:
        return "*";
    case VK_ADD:
        return "+";
    case VK_SUBTRACT:
        return "-";
    case VK_DIVIDE:
        return "/";
    case VK_DECIMAL:
        return ".";
    default:
        return {};
    }
}

bool isModifierKey(UINT vk)
{
    switch (vk) {
    case VK_CONTROL:
    case VK_LCONTROL:
    case VK_RCONTROL:
    case VK_MENU:
    case VK_LMENU:
    case VK_RMENU:
    case VK_SHIFT:
    case VK_LSHIFT:
    case VK_RSHIFT:
    case VK_LWIN:
    case VK_RWIN:
        return true;
    default:
        return false;
    }
}

class WindowsInputTracker final : public InputTracker
{
public:
    ~WindowsInputTracker() override
    {
        stop();
    }

    std::expected<void, std::string> start() override
    {
        stop();
        m_stop.store(false);
        auto ready = std::make_shared<std::promise<DWORD>>();
        auto future = ready->get_future();
        m_thread = std::thread([this, ready] { runHook(std::move(ready)); });
        const DWORD tid = future.get();
        if (tid == 0) {
            m_stop.store(true);
            if (m_thread.joinable()) {
                m_thread.join();
            }
            return std::unexpected("cannot install keyboard hook");
        }
        m_hookThreadId.store(tid);
        return {};
    }

    void stop() override
    {
        m_stop.store(true);
        const DWORD tid = m_hookThreadId.exchange(0);
        if (tid != 0) {
            PostThreadMessageW(tid, WM_QUIT, 0, 0);
        }
        if (m_thread.joinable()) {
            m_thread.join();
        }
    }

    InputSnapshot poll() override
    {
        InputSnapshot snapshot;
        POINT point{};
        if (GetCursorPos(&point)) {
            snapshot.cursorX = point.x;
            snapshot.cursorY = point.y;
            snapshot.cursorValid = true;
        }
        snapshot.leftButtonDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        {
            std::lock_guard lock(m_mutex);
            snapshot.keyLabels.assign(m_keys.begin(), m_keys.end());
            m_keys.clear();
        }
        return snapshot;
    }

    void clear() override
    {
        std::lock_guard lock(m_mutex);
        m_keys.clear();
    }

private:
    static LRESULT CALLBACK keyboardProc(int code, WPARAM wParam, LPARAM lParam)
    {
        if (code == HC_ACTION &&
            (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN))
        {
            const auto *info =
                reinterpret_cast<const KBDLLHOOKSTRUCT *>(lParam);
            if (info) {
                auto *tracker = activeTracker();
                if (tracker) {
                    tracker->recordKey(info->vkCode);
                }
            }
        }
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }

    static WindowsInputTracker *activeTracker()
    {
        return s_activeTracker.load();
    }

    void recordKey(UINT vk)
    {
        if (isModifierKey(vk)) {
            return;
        }
        const std::string name = keyName(vk);
        if (name.empty()) {
            return;
        }
        std::string label;
        if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) {
            label += "Ctrl+";
        }
        if ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0) {
            label += "Alt+";
        }
        if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) {
            label += "Shift+";
        }
        if (((GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) &
             0x8000) != 0)
        {
            label += "Win+";
        }
        label += name;
        std::lock_guard lock(m_mutex);
        if (m_keys.size() >= 64) {
            m_keys.pop_front();
        }
        m_keys.push_back(std::move(label));
    }

    void runHook(std::shared_ptr<std::promise<DWORD>> ready)
    {
        HHOOK hook = SetWindowsHookExW(WH_KEYBOARD_LL,
                                       &WindowsInputTracker::keyboardProc,
                                       GetModuleHandleW(nullptr), 0);
        if (!hook) {
            ready->set_value(0);
            return;
        }
        s_activeTracker.store(this);
        ready->set_value(GetCurrentThreadId());
        MSG message{};
        while (!m_stop.load() && GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        s_activeTracker.store(nullptr);
        UnhookWindowsHookEx(hook);
    }

    static inline std::atomic<WindowsInputTracker *> s_activeTracker{nullptr};

    std::thread m_thread;
    std::atomic_bool m_stop{false};
    std::atomic<DWORD> m_hookThreadId{0};
    std::mutex m_mutex;
    std::deque<std::string> m_keys;
};
} // namespace

std::unique_ptr<InputTracker> createInputTracker()
{
    return std::make_unique<WindowsInputTracker>();
}
} // namespace zenny::core
