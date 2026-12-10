#include "../core/selection_revision.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

// clang-format off
#include <windows.h>
// clang-format on

namespace zenny::core
{
namespace
{
struct ClipboardSnapshot
{
    std::vector<std::pair<UINT, HGLOBAL>> data;

    ~ClipboardSnapshot()
    {
        for (const auto &[format, memory] : data) {
            if (memory) {
                GlobalFree(memory);
            }
        }
    }

    ClipboardSnapshot() = default;
    ClipboardSnapshot(const ClipboardSnapshot &) = delete;
    ClipboardSnapshot &operator=(const ClipboardSnapshot &) = delete;
};

bool openClipboard()
{
    for (int i = 0; i < 10; ++i) {
        if (OpenClipboard(nullptr)) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

std::expected<void, std::string> captureClipboard(ClipboardSnapshot &snapshot)
{
    if (!openClipboard()) {
        return std::unexpected("cannot open clipboard");
    }
    UINT format = 0;
    bool ok = true;
    while ((format = EnumClipboardFormats(format)) != 0) {
        if (format == CF_BITMAP || format == CF_PALETTE ||
            format == CF_METAFILEPICT || format == CF_ENHMETAFILE ||
            format == CF_OWNERDISPLAY ||
            (format >= CF_GDIOBJFIRST && format <= CF_GDIOBJLAST))
        {
            ok = false;
            break;
        }
        const auto source = GetClipboardData(format);
        const auto size = source ? GlobalSize(source) : 0;
        if (!size) {
            ok = false;
            break;
        }
        auto copy = GlobalAlloc(GMEM_MOVEABLE, size);
        auto from = GlobalLock(source);
        auto to = copy ? GlobalLock(copy) : nullptr;
        if (!from || !to) {
            if (from) {
                GlobalUnlock(source);
            }
            if (to) {
                GlobalUnlock(copy);
            }
            if (copy) {
                GlobalFree(copy);
            }
            ok = false;
            break;
        }
        std::memcpy(to, from, size);
        GlobalUnlock(source);
        GlobalUnlock(copy);
        snapshot.data.emplace_back(format, copy);
    }
    CloseClipboard();
    if (!ok) {
        return std::unexpected(
            "clipboard contains data that cannot be safely preserved");
    }
    return {};
}

bool restoreClipboard(ClipboardSnapshot &snapshot)
{
    if (!openClipboard()) {
        return false;
    }
    bool ok = EmptyClipboard();
    for (auto &[format, memory] : snapshot.data) {
        if (SetClipboardData(format, memory)) {
            memory = nullptr;
        }
        else {
            ok = false;
        }
    }
    CloseClipboard();
    return ok;
}

bool waitForModifiers()
{
    const auto released = [] {
        for (const int key : {VK_CONTROL, VK_MENU, VK_SHIFT, VK_LWIN, VK_RWIN})
        {
            if (GetAsyncKeyState(key) & 0x8000) {
                return false;
            }
        }
        return true;
    };
    for (int i = 0; i < 150 && !released(); ++i) {
        Sleep(20);
    }
    return released();
}

HWND focusedControl(HWND window)
{
    GUITHREADINFO info = {sizeof(GUITHREADINFO)};
    const DWORD thread = GetWindowThreadProcessId(window, nullptr);
    return thread && GetGUIThreadInfo(thread, &info) ? info.hwndFocus : nullptr;
}

bool sendCopy()
{
    INPUT inputs[4]{};
    inputs[0].type = inputs[1].type = inputs[2].type = inputs[3].type =
        INPUT_KEYBOARD;
    inputs[0].ki.wVk = inputs[3].ki.wVk = VK_CONTROL;
    inputs[1].ki.wVk = inputs[2].ki.wVk = 'C';
    inputs[2].ki.dwFlags = inputs[3].ki.dwFlags = KEYEVENTF_KEYUP;
    return SendInput(4, inputs, sizeof(INPUT)) == 4;
}

std::expected<std::string, std::string> clipboardText()
{
    if (!openClipboard()) {
        return std::unexpected("cannot open clipboard");
    }
    const auto handle = GetClipboardData(CF_UNICODETEXT);
    if (!handle) {
        CloseClipboard();
        return std::unexpected("selection is not text");
    }
    const auto *wide = static_cast<const wchar_t *>(GlobalLock(handle));
    if (!wide) {
        CloseClipboard();
        return std::unexpected("cannot read clipboard text");
    }
    const int length = static_cast<int>(wcslen(wide));
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide, length, nullptr, 0,
                                         nullptr, nullptr);
    std::string text(static_cast<std::size_t>(size), '\0');
    const int converted =
        size ? WideCharToMultiByte(CP_UTF8, 0, wide, length, text.data(), size,
                                   nullptr, nullptr)
             : 0;
    GlobalUnlock(handle);
    CloseClipboard();
    if (size && !converted) {
        return std::unexpected("cannot convert selection text");
    }
    return text;
}

std::expected<std::string, std::string> copySelection()
{
    const auto sequence = GetClipboardSequenceNumber();
    if (!sendCopy()) {
        return std::unexpected("cannot send copy shortcut");
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    while (GetClipboardSequenceNumber() == sequence) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return std::unexpected("the focused control did not copy text");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return clipboardText();
}

std::expected<std::string, std::string> readSelection()
{
    ClipboardSnapshot snapshot;
    auto captured = captureClipboard(snapshot);
    if (!captured) {
        return std::unexpected(captured.error());
    }
    auto text = copySelection();
    if (!restoreClipboard(snapshot)) {
        return std::unexpected("cannot restore clipboard");
    }
    return text;
}

std::string trim(std::string text)
{
    const auto blank = [](unsigned char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    const auto begin = std::find_if_not(text.begin(), text.end(), blank);
    const auto end = std::find_if_not(text.rbegin(), text.rend(), blank).base();
    if (begin >= end) {
        return {};
    }
    return std::string(begin, end);
}
} // namespace

std::expected<void, std::string> reviseActiveSelection(
    const std::function<
        std::expected<std::string, std::string>(std::string_view)> &revise,
    TextOutputOptions options)
{
    if (!revise) {
        return std::unexpected("no revision handler");
    }
    if (!waitForModifiers()) {
        return std::unexpected("shortcut modifiers remain pressed");
    }
    const HWND window = GetForegroundWindow();
    if (!window) {
        return std::unexpected("no foreground window");
    }
    const HWND focus = focusedControl(window);
    if (!focus) {
        return std::unexpected("no focused control");
    }
    auto selection = readSelection();
    if (!selection) {
        return std::unexpected(selection.error());
    }
    if (trim(*selection).empty()) {
        return std::unexpected("no selected text");
    }
    auto revised = revise(*selection);
    if (!revised) {
        return std::unexpected(revised.error());
    }
    const auto text = trim(std::move(*revised));
    if (text.empty() || text == *selection) {
        return {};
    }
    if (GetForegroundWindow() != window || focusedControl(window) != focus) {
        return std::unexpected("target window changed during revision");
    }
    auto current = readSelection();
    if (!current || *current != *selection) {
        return std::unexpected("selection changed during revision");
    }
    auto written = outputTextToActiveWindow(text, options);
    if (!written) {
        return std::unexpected("revision input: " + written.error());
    }
    return {};
}
} // namespace zenny::core
