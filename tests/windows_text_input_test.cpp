#include "core/desktop_text_input.h"
#include <cstdlib>
#include <string>
#include <windows.h>

int main()
{
    if (!std::getenv("ZENNY_TEST_TEXT_INPUT")) {
        return 77;
    }
    HWND edit =
        CreateWindowExW(0, L"EDIT", L"", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                        CW_USEDEFAULT, CW_USEDEFAULT, 400, 120, nullptr,
                        nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!edit) {
        return 1;
    }
    SetForegroundWindow(edit);
    SetFocus(edit);
    Sleep(100);
    if (GetForegroundWindow() != edit) {
        DestroyWindow(edit);
        return 77;
    }
    const auto result = zenny::core::typeTextToActiveWindow("中文 Zenny");
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    wchar_t buffer[128]{};
    GetWindowTextW(edit, buffer, 128);
    const bool ok = result && std::wstring(buffer) == L"中文 Zenny";
    DestroyWindow(edit);
    return ok ? 0 : 1;
}
