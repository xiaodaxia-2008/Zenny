#include "core/desktop_text_input.h"
#include <cstdlib>
#include <future>
#include <iostream>
#include <ole2.h>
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
    const HWND foreground = GetForegroundWindow();
    const DWORD foregroundThread =
        foreground ? GetWindowThreadProcessId(foreground, nullptr) : 0;
    const DWORD currentThread = GetCurrentThreadId();
    const BOOL attached =
        foregroundThread && foregroundThread != currentThread &&
        AttachThreadInput(currentThread, foregroundThread, TRUE);
    BringWindowToTop(edit);
    SetForegroundWindow(edit);
    SetFocus(edit);
    if (attached) {
        AttachThreadInput(currentThread, foregroundThread, FALSE);
    }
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
    bool ok = result && std::wstring(buffer) == L"中文 Zenny";
    if (FAILED(OleInitialize(nullptr))) {
        DestroyWindow(edit);
        return 1;
    }
    IDataObject *original = nullptr;
    if (FAILED(OleGetClipboard(&original))) {
        OleUninitialize();
        DestroyWindow(edit);
        return 1;
    }
    auto clipboard = zenny::core::outputTextToActiveWindow(
        "粘贴文本", {.useClipboard = false, .copyToClipboard = true});
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    SetWindowTextW(edit, L"");
    auto paste = std::async(std::launch::async, [] {
        return zenny::core::outputTextToActiveWindow(
            "其他文本", {.useClipboard = true, .restoreClipboard = true});
    });
    while (paste.wait_for(std::chrono::milliseconds(5)) !=
           std::future_status::ready)
    {
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    GetWindowTextW(edit, buffer, 128);
    auto pasted = paste.get();
    if (!clipboard) {
        std::cerr << "clipboard write: " << clipboard.error() << '\n';
    }
    if (!pasted) {
        std::cerr << "paste: " << pasted.error() << '\n';
    }
    if (std::wstring(buffer) != L"其他文本") {
        std::cerr << "paste text differs\n";
    }
    ok = ok && clipboard && pasted && std::wstring(buffer) == L"其他文本";
    if (OpenClipboard(nullptr)) {
        auto handle = GetClipboardData(CF_UNICODETEXT);
        const auto *text =
            handle ? static_cast<const wchar_t *>(GlobalLock(handle)) : nullptr;
        if (!text || std::wstring(text) != L"粘贴文本") {
            std::cerr << "clipboard restore differs\n";
        }
        ok = ok && text && std::wstring(text) == L"粘贴文本";
        if (text) {
            GlobalUnlock(handle);
        }
        CloseClipboard();
    }
    else {
        ok = false;
    }
    OleSetClipboard(original);
    OleFlushClipboard();
    if (original) {
        original->Release();
    }
    OleUninitialize();
    DestroyWindow(edit);
    return ok ? 0 : 1;
}
