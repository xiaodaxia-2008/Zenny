#include "../core/desktop_text_input.h"

#include <initializer_list>
#include <limits>
#include <string>

// clang-format off
#include <windows.h>
#include <imm.h>
// clang-format on

namespace zenny::core
{
std::expected<void, std::string> typeTextToActiveWindow(std::string_view utf8)
{
    if (utf8.empty()) {
        return {};
    }
    const auto modifiersReleased = [] {
        for (const int key : {VK_CONTROL, VK_MENU, VK_SHIFT, VK_LWIN, VK_RWIN})
        {
            if (GetAsyncKeyState(key) & 0x8000) {
                return false;
            }
        }
        return true;
    };
    for (int i = 0; i < 150 && !modifiersReleased(); ++i) {
        Sleep(20);
    }
    if (!modifiersReleased()) {
        return std::unexpected("shortcut modifiers remain pressed");
    }
    if (utf8.size() >
        static_cast<std::size_t>((std::numeric_limits<int>::max)()))
    {
        return std::unexpected("text is too long");
    }
    const int length =
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                            static_cast<int>(utf8.size()), nullptr, 0);
    if (!length) {
        return std::unexpected("text is not valid UTF-8");
    }
    std::wstring text(static_cast<std::size_t>(length), L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                             static_cast<int>(utf8.size()), text.data(),
                             length))
    {
        return std::unexpected("cannot convert text to UTF-16");
    }
    const HWND window = GetForegroundWindow();
    if (!window) {
        return std::unexpected("no foreground window");
    }
    const DWORD targetThread = GetWindowThreadProcessId(window, nullptr);
    const DWORD currentThread = GetCurrentThreadId();
    const BOOL attached = targetThread != currentThread &&
                          AttachThreadInput(currentThread, targetThread, TRUE);
    HIMC context = ImmGetContext(window);
    const BOOL wasOpen = context ? ImmGetOpenStatus(context) : FALSE;
    if (context) {
        ImmSetOpenStatus(context, FALSE);
    }
    DWORD failure = 0;
    bool failed = false;
    for (const wchar_t unit : text) {
        if (!unit) {
            continue;
        }
        INPUT inputs[2]{};
        inputs[0].type = INPUT_KEYBOARD;
        inputs[0].ki.wScan = static_cast<WORD>(unit);
        inputs[0].ki.dwFlags = KEYEVENTF_UNICODE;
        inputs[1] = inputs[0];
        inputs[1].ki.dwFlags |= KEYEVENTF_KEYUP;
        if (SendInput(2, inputs, sizeof(INPUT)) != 2) {
            failed = true;
            failure = GetLastError();
            break;
        }
        if (unit < 0x80) {
            Sleep(15);
        }
    }
    if (context) {
        ImmSetOpenStatus(context, wasOpen);
        ImmReleaseContext(window, context);
    }
    if (attached) {
        AttachThreadInput(currentThread, targetThread, FALSE);
    }
    if (failed) {
        return std::unexpected("text input failed: " + std::to_string(failure));
    }
    return {};
}
} // namespace zenny::core
