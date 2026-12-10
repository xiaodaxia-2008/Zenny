#include "core/selection_revision.h"
#include <cstdlib>
#include <cwchar>
#include <future>
#include <iostream>
#include <string>
#include <windows.h>

namespace
{
void pump()
{
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

template <typename Callable>
auto runPumping(Callable callable)
{
    auto future = std::async(std::launch::async, callable);
    while (future.wait_for(std::chrono::milliseconds(5)) !=
           std::future_status::ready)
    {
        pump();
        Sleep(1);
    }
    pump();
    return future.get();
}

bool setClipboard(const wchar_t *text)
{
    if (!OpenClipboard(nullptr)) {
        return false;
    }
    EmptyClipboard();
    const auto size = (wcslen(text) + 1) * sizeof(wchar_t);
    auto memory = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!memory) {
        CloseClipboard();
        return false;
    }
    auto *data = static_cast<wchar_t *>(GlobalLock(memory));
    std::wmemcpy(data, text, wcslen(text) + 1);
    GlobalUnlock(memory);
    const bool ok = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
    CloseClipboard();
    return ok;
}

bool clipboardIs(const wchar_t *text)
{
    if (!OpenClipboard(nullptr)) {
        return false;
    }
    const auto handle = GetClipboardData(CF_UNICODETEXT);
    const auto *data =
        handle ? static_cast<const wchar_t *>(GlobalLock(handle)) : nullptr;
    const bool ok = data && std::wstring(data) == text;
    if (data) {
        GlobalUnlock(handle);
    }
    CloseClipboard();
    return ok;
}

HWND createEdit(const wchar_t *text)
{
    HWND edit =
        CreateWindowExW(0, L"EDIT", text, WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                        CW_USEDEFAULT, CW_USEDEFAULT, 400, 120, nullptr,
                        nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!edit) {
        return nullptr;
    }
    const HWND foreground = GetForegroundWindow();
    const DWORD foregroundThread =
        foreground ? GetWindowThreadProcessId(foreground, nullptr) : 0;
    const DWORD currentThread = GetCurrentThreadId();
    const bool attached =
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
        std::cerr << "window could not take the foreground\n";
        DestroyWindow(edit);
        return nullptr;
    }
    return edit;
}
} // namespace

int main()
{
    if (!std::getenv("ZENNY_TEST_SELECTION_REVISION")) {
        return 77;
    }
    bool ok = true;
    HWND edit = createEdit(L"hello world");
    if (!edit) {
        return 77;
    }
    SendMessageW(edit, EM_SETSEL, 0, -1);
    setClipboard(L"keep");
    auto replaced = runPumping([&] {
        return zenny::core::reviseActiveSelection(
            [](std::string_view text) {
                return text == "hello world"
                           ? std::expected<std::string, std::string>("HELLO")
                           : std::unexpected("unexpected selection");
            },
            {.useClipboard = true, .restoreClipboard = true});
    });
    wchar_t buffer[128]{};
    GetWindowTextW(edit, buffer, 128);
    if (!replaced) {
        std::cerr << "revise: " << replaced.error() << '\n';
    }
    if (std::wstring(buffer) != L"HELLO") {
        std::cerr << "revised text differs\n";
    }
    if (!clipboardIs(L"keep")) {
        std::cerr << "clipboard was not restored\n";
    }
    ok = ok && replaced && std::wstring(buffer) == L"HELLO" &&
         clipboardIs(L"keep");

    SetWindowTextW(edit, L"first");
    SendMessageW(edit, EM_SETSEL, 0, -1);
    auto aborted = runPumping([&] {
        return zenny::core::reviseActiveSelection(
            [&](std::string_view) {
                SetWindowTextW(edit, L"changed");
                return std::expected<std::string, std::string>("REVISED");
            },
            {.useClipboard = true, .restoreClipboard = true});
    });
    GetWindowTextW(edit, buffer, 128);
    if (aborted) {
        std::cerr << "changed selection was overwritten\n";
    }
    if (std::wstring(buffer) != L"changed") {
        std::cerr << "unexpected text after aborted revision\n";
    }
    ok = ok && !aborted && std::wstring(buffer) == L"changed";
    DestroyWindow(edit);
    return ok ? 0 : 1;
}
