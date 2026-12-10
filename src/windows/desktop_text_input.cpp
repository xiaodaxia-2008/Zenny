#include "../core/desktop_text_input.h"

#include <cstring>
#include <initializer_list>
#include <limits>
#include <string>
#include <vector>

// clang-format off
#include <windows.h>
#include <imm.h>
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

std::expected<void, std::string> captureClipboard(ClipboardSnapshot &snapshot)
{
    if (!OpenClipboard(nullptr)) {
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
    if (!OpenClipboard(nullptr)) {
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

std::expected<void, std::string> setClipboardText(std::string_view utf8)
{
    if (utf8.size() >
        static_cast<std::size_t>((std::numeric_limits<int>::max)()))
    {
        return std::unexpected("text is too long");
    }
    const auto length =
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                            static_cast<int>(utf8.size()), nullptr, 0);
    if (!length) {
        return std::unexpected("text is not valid UTF-8");
    }
    HGLOBAL memory =
        GlobalAlloc(GMEM_MOVEABLE,
                    (static_cast<std::size_t>(length) + 1) * sizeof(wchar_t));
    if (!memory) {
        return std::unexpected("cannot allocate clipboard text");
    }
    auto *data = static_cast<wchar_t *>(GlobalLock(memory));
    if (!data) {
        GlobalFree(memory);
        return std::unexpected("cannot lock clipboard text");
    }
    const int converted =
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                            static_cast<int>(utf8.size()), data, length);
    data[length] = L'\0';
    GlobalUnlock(memory);
    if (!converted) {
        GlobalFree(memory);
        return std::unexpected("cannot convert clipboard text");
    }
    if (!OpenClipboard(nullptr)) {
        GlobalFree(memory);
        return std::unexpected("cannot open clipboard");
    }
    const bool ok =
        EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory);
    CloseClipboard();
    if (!ok) {
        GlobalFree(memory);
        return std::unexpected("cannot set clipboard text");
    }
    return {};
}
} // namespace

std::expected<void, std::string>
outputTextToActiveWindow(std::string_view utf8, TextOutputOptions options)
{
    if (utf8.empty()) {
        return {};
    }
    if (!waitForModifiers()) {
        return std::unexpected("shortcut modifiers remain pressed");
    }
    if (!options.useClipboard) {
        auto result = typeTextToActiveWindow(utf8);
        if (!result || !options.copyToClipboard) {
            return result;
        }
        return setClipboardText(utf8);
    }
    ClipboardSnapshot previous;
    const bool restore = options.restoreClipboard && !options.copyToClipboard;
    if (restore) {
        auto captured = captureClipboard(previous);
        if (!captured) {
            return captured;
        }
    }
    auto written = setClipboardText(utf8);
    if (!written) {
        if (restore) {
            (void)restoreClipboard(previous);
        }
        return written;
    }
    const auto sequence = GetClipboardSequenceNumber();
    INPUT keys[4]{};
    keys[0].type = keys[1].type = keys[2].type = keys[3].type = INPUT_KEYBOARD;
    keys[0].ki.wVk = keys[3].ki.wVk = VK_CONTROL;
    keys[1].ki.wVk = keys[2].ki.wVk = 'V';
    keys[2].ki.dwFlags = keys[3].ki.dwFlags = KEYEVENTF_KEYUP;
    const auto sent = SendInput(4, keys, sizeof(INPUT));
    if (restore) {
        Sleep(100);
        if (GetClipboardSequenceNumber() == sequence) {
            if (!restoreClipboard(previous)) {
                return std::unexpected("cannot restore clipboard");
            }
        }
    }
    if (sent != 4) {
        return std::unexpected("cannot send paste shortcut");
    }
    return {};
}

std::expected<void, std::string> typeTextToActiveWindow(std::string_view utf8)
{
    if (utf8.empty()) {
        return {};
    }
    if (!waitForModifiers()) {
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
