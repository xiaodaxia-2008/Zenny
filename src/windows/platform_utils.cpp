#include "../platform_utils.h"
#include "../logging.h"

#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QMimeData>
#include <QString>
#include <QThread>
#include <QVector>

#include <Windows.h>

namespace zenny
{

static bool modifiersReleased();
static HWND focusedWindow(HWND foreground);

void configureNonActivatingOverlay(WId windowId)
{
    HWND hwnd = reinterpret_cast<HWND>(windowId);
    if (!hwnd) {
        return;
    }
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style | WS_EX_NOACTIVATE);
}

static bool tryClipboardPaste(const QString &text)
{
    HWND hwnd = GetForegroundWindow();
    if (!hwnd) {
        return false;
    }

    if (!OpenClipboard(nullptr)) {
        return false;
    }

    EmptyClipboard();

    const int len = text.length();
    HGLOBAL hGlobal = GlobalAlloc(GMEM_MOVEABLE, static_cast<size_t>(len + 1) *
                                                     sizeof(wchar_t));
    if (!hGlobal) {
        CloseClipboard();
        return false;
    }

    auto *dst = static_cast<wchar_t *>(GlobalLock(hGlobal));
    text.toWCharArray(dst);
    dst[len] = L'\0';
    GlobalUnlock(hGlobal);

    if (!SetClipboardData(CF_UNICODETEXT, hGlobal)) {
        GlobalFree(hGlobal);
        CloseClipboard();
        return false;
    }
    CloseClipboard();

    const DWORD seqBefore = GetClipboardSequenceNumber();
    for (int tries = 0; tries < 50; ++tries) {
        if (GetClipboardSequenceNumber() != seqBefore) {
            break;
        }
        Sleep(10);
    }
    Sleep(20);

    INPUT ctrlV[4] = {};
    ctrlV[0].type = INPUT_KEYBOARD;
    ctrlV[0].ki.wVk = VK_CONTROL;
    ctrlV[1].type = INPUT_KEYBOARD;
    ctrlV[1].ki.wVk = 'V';
    ctrlV[2].type = INPUT_KEYBOARD;
    ctrlV[2].ki.wVk = 'V';
    ctrlV[2].ki.dwFlags = KEYEVENTF_KEYUP;
    ctrlV[3].type = INPUT_KEYBOARD;
    ctrlV[3].ki.wVk = VK_CONTROL;
    ctrlV[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(4, ctrlV, sizeof(INPUT));

    return true;
}

static void sendViaSendInput(const QString &text)
{
    HWND hwnd = GetForegroundWindow();
    if (!hwnd) {
        SPDLOG_WARN("Text input cancelled: no foreground window");
        return;
    }

    wchar_t windowClass[256] = {};
    GetClassNameW(hwnd, windowClass, 256);
    HWND focus = focusedWindow(hwnd);
    SPDLOG_DEBUG("Text input target: foreground={}, focus={}, class={}",
                 reinterpret_cast<quintptr>(hwnd),
                 reinterpret_cast<quintptr>(focus),
                 QString::fromWCharArray(windowClass));

    DWORD tid = GetWindowThreadProcessId(hwnd, nullptr);
    DWORD ourTid = GetCurrentThreadId();
    const BOOL attached =
        (tid != ourTid) ? AttachThreadInput(ourTid, tid, TRUE) : FALSE;

    HIMC himc = ImmGetContext(hwnd);
    const BOOL wasOpen = himc ? ImmGetOpenStatus(himc) : FALSE;
    if (himc) {
        ImmSetOpenStatus(himc, FALSE);
    }

    bool inputFailed = false;
    DWORD inputError = 0;
    for (const QChar ch : text) {
        const ushort code = ch.unicode();
        if (code == 0) {
            continue;
        }

        INPUT pair[2] = {};
        pair[0].type = INPUT_KEYBOARD;
        pair[0].ki.wVk = 0;
        pair[0].ki.wScan = code;
        pair[0].ki.dwFlags = KEYEVENTF_UNICODE;

        pair[1].type = INPUT_KEYBOARD;
        pair[1].ki.wVk = 0;
        pair[1].ki.wScan = code;
        pair[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;

        if (SendInput(2, pair, sizeof(INPUT)) != 2) {
            inputFailed = true;
            inputError = GetLastError();
            break;
        }

        if (code < 0x80) {
            Sleep(15);
        }
    }

    if (himc) {
        ImmSetOpenStatus(himc, wasOpen);
        ImmReleaseContext(hwnd, himc);
    }

    if (attached) {
        AttachThreadInput(ourTid, tid, FALSE);
    }
    if (inputFailed) {
        SPDLOG_WARN("Text input failed: SendInput returned an incomplete "
                    "result (error {})",
                    inputError);
    }
}

static bool isTerminalWindow(HWND hwnd)
{
    wchar_t cls[256];
    if (!GetClassNameW(hwnd, cls, 256)) {
        return false;
    }
    return wcscmp(cls, L"ConsoleWindowClass") == 0 ||
           wcscmp(cls, L"CASCADIA_HOSTING_WINDOW_CLASS") == 0;
}

static bool sendCtrlChord(WORD keyCode)
{
    INPUT keyDown = {};
    keyDown.type = INPUT_KEYBOARD;
    keyDown.ki.wVk = keyCode;

    INPUT keyUp = {};
    keyUp.type = INPUT_KEYBOARD;
    keyUp.ki.wVk = keyCode;
    keyUp.ki.dwFlags = KEYEVENTF_KEYUP;

    const bool ctrlDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    if (ctrlDown) {
        INPUT keyEvents[2] = {keyDown, keyUp};
        return SendInput(2, keyEvents, sizeof(INPUT)) == 2;
    }

    INPUT inputs[4] = {};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = VK_CONTROL;
    inputs[1] = keyDown;
    inputs[2] = keyUp;
    inputs[3].type = INPUT_KEYBOARD;
    inputs[3].ki.wVk = VK_CONTROL;
    inputs[3].ki.dwFlags = KEYEVENTF_KEYUP;
    return SendInput(4, inputs, sizeof(INPUT)) == 4;
}

namespace
{
HHOOK selectionKeyboardHook = nullptr;
HHOOK selectionMouseHook = nullptr;
quint64 selectionInputGeneration = 0;

LRESULT CALLBACK selectionKeyboardProc(int code, WPARAM message, LPARAM data)
{
    if (code == HC_ACTION &&
        (message == WM_KEYDOWN || message == WM_SYSKEYDOWN))
    {
        const auto *event = reinterpret_cast<KBDLLHOOKSTRUCT *>(data);
        if (!(event->flags & LLKHF_INJECTED)) {
            ++selectionInputGeneration;
        }
    }
    return CallNextHookEx(selectionKeyboardHook, code, message, data);
}

LRESULT CALLBACK selectionMouseProc(int code, WPARAM message, LPARAM data)
{
    if (code == HC_ACTION && message != WM_MOUSEMOVE) {
        const auto *event = reinterpret_cast<MSLLHOOKSTRUCT *>(data);
        if (!(event->flags & LLMHF_INJECTED)) {
            ++selectionInputGeneration;
        }
    }
    return CallNextHookEx(selectionMouseHook, code, message, data);
}

bool ensureSelectionHooks()
{
    if (!selectionKeyboardHook) {
        selectionKeyboardHook =
            SetWindowsHookExW(WH_KEYBOARD_LL, selectionKeyboardProc,
                              GetModuleHandleW(nullptr), 0);
    }
    if (!selectionMouseHook) {
        selectionMouseHook = SetWindowsHookExW(WH_MOUSE_LL, selectionMouseProc,
                                               GetModuleHandleW(nullptr), 0);
    }
    return selectionKeyboardHook && selectionMouseHook;
}
} // namespace

static HWND focusedWindow(HWND foreground)
{
    GUITHREADINFO info = {sizeof(GUITHREADINFO)};
    const DWORD thread = GetWindowThreadProcessId(foreground, nullptr);
    return thread && GetGUIThreadInfo(thread, &info) ? info.hwndFocus : nullptr;
}

static bool modifiersReleased()
{
    for (const int key : {VK_CONTROL, VK_SHIFT, VK_MENU, VK_LWIN, VK_RWIN}) {
        if ((GetAsyncKeyState(key) & 0x8000) != 0) {
            return false;
        }
    }
    return true;
}

static QString copySelection(HWND hwnd, HWND focus)
{
    if (!hwnd || !focus || GetForegroundWindow() != hwnd ||
        focusedWindow(hwnd) != focus)
    {
        return {};
    }

    QClipboard *clipboard = QApplication::clipboard();
    if (!clipboard) {
        return {};
    }

    auto *originalData = new QMimeData();
    if (const QMimeData *currentData = clipboard->mimeData()) {
        for (const QString &format : currentData->formats()) {
            originalData->setData(format, currentData->data(format));
        }
    }

    const DWORD sequenceBefore = GetClipboardSequenceNumber();
    if (!sendCtrlChord('C')) {
        SPDLOG_WARN("AI correction: Ctrl+C injection failed");
        delete originalData;
        return {};
    }

    bool clipboardChanged = false;
    QElapsedTimer timeout;
    timeout.start();
    while (timeout.elapsed() < 1500) {
        if (GetClipboardSequenceNumber() != sequenceBefore) {
            clipboardChanged = true;
            break;
        }
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 10);
        Sleep(10);
    }

    QString result;
    if (clipboardChanged) {
        result = clipboard->text();
    }

    if (clipboardChanged) {
        clipboard->setMimeData(originalData);
    }
    else {
        delete originalData;
    }
    if (!clipboardChanged || GetForegroundWindow() != hwnd ||
        focusedWindow(hwnd) != focus)
    {
        SPDLOG_WARN("AI correction: copy failed or focus changed (clipboard "
                    "changed: {})",
                    clipboardChanged);
        result.clear();
    }
    return result;
}

SelectedTextSnapshot readSelectedText()
{
    SelectedTextSnapshot selection;
    const HWND window = GetForegroundWindow();
    const HWND focus = window ? focusedWindow(window) : nullptr;
    if (!window || !focus) {
        return selection;
    }

    // The shortcut is delivered on key-down; do not inject Ctrl+C while
    // Ctrl, Alt, Shift or Win is still physically held down.
    for (int i = 0; i < 150 && !modifiersReleased(); ++i) {
        Sleep(20);
    }
    if (!modifiersReleased()) {
        return selection;
    }

    if (!ensureSelectionHooks()) {
        SPDLOG_WARN("AI correction: input monitoring could not be started");
        return {};
    }
    const quint64 inputGeneration = selectionInputGeneration;
    selection.text = copySelection(window, focus);
    if (selection.text.isEmpty() || inputGeneration != selectionInputGeneration)
    {
        SPDLOG_WARN(
            "AI correction: selection is empty or input changed during copy");
        return {};
    }
    selection.window = reinterpret_cast<quintptr>(window);
    selection.focus = reinterpret_cast<quintptr>(focus);
    selection.inputGeneration = selectionInputGeneration;
    return selection;
}

void pasteTextToActiveWindow(const QString &text, bool useClipboard,
                             bool copyToClipboard, bool restoreClipboard)
{
    if (text.isEmpty()) {
        return;
    }

    // A modifier-only hotkey may still be held after recognition finishes.
    for (int i = 0; i < 150 && !modifiersReleased(); ++i) {
        Sleep(20);
    }
    if (!modifiersReleased()) {
        SPDLOG_WARN("Text input cancelled: shortcut modifiers remain pressed");
        return;
    }

    HWND hwnd = GetForegroundWindow();
    if (!hwnd) {
        return;
    }

    if (useClipboard) {
        if (isTerminalWindow(hwnd)) {
            if (!tryClipboardPaste(text)) {
                sendViaSendInput(text);
            }
        }
        else {
            // Use Qt clipboard + Ctrl+V with optional restore
            QClipboard *clipboard = QApplication::clipboard();
            QMimeData *originalData = nullptr;

            // Save original clipboard only when we intend to restore it
            const bool shouldRestore = restoreClipboard && !copyToClipboard;
            if (shouldRestore) {
                const QMimeData *currentData = clipboard->mimeData();
                originalData = new QMimeData();
                for (const QString &format : currentData->formats()) {
                    originalData->setData(format, currentData->data(format));
                }
            }

            clipboard->setText(text);

            INPUT inputs[4] = {};
            inputs[0].type = INPUT_KEYBOARD;
            inputs[0].ki.wVk = VK_CONTROL;
            inputs[1].type = INPUT_KEYBOARD;
            inputs[1].ki.wVk = 'V';
            inputs[2].type = INPUT_KEYBOARD;
            inputs[2].ki.wVk = 'V';
            inputs[2].ki.dwFlags = KEYEVENTF_KEYUP;
            inputs[3].type = INPUT_KEYBOARD;
            inputs[3].ki.wVk = VK_CONTROL;
            inputs[3].ki.dwFlags = KEYEVENTF_KEYUP;
            SendInput(4, inputs, sizeof(INPUT));

            if (shouldRestore && originalData) {
                QThread::msleep(50);
                clipboard->setMimeData(originalData);
            }
        }
    }
    else {
        sendViaSendInput(text);

        if (copyToClipboard) {
            QClipboard *clipboard = QApplication::clipboard();
            clipboard->setText(text);
        }
    }
}

bool replaceSelectedText(const SelectedTextSnapshot &selection,
                         const QString &text, bool useClipboard,
                         bool copyToClipboard, bool restoreClipboard)
{
    const HWND hwnd = GetForegroundWindow();
    const HWND focus = hwnd ? focusedWindow(hwnd) : nullptr;
    if (text.isEmpty() || !hwnd || !focus ||
        reinterpret_cast<quintptr>(hwnd) != selection.window ||
        reinterpret_cast<quintptr>(focus) != selection.focus ||
        selectionInputGeneration != selection.inputGeneration ||
        !modifiersReleased())
    {
        SPDLOG_WARN("AI correction: target, input or modifier state changed "
                    "before replacement");
        return false;
    }

    // Verify the selected contents again before replacing them.
    if (copySelection(hwnd, focus) != selection.text ||
        selectionInputGeneration != selection.inputGeneration ||
        GetForegroundWindow() != hwnd || focusedWindow(hwnd) != focus)
    {
        SPDLOG_WARN(
            "AI correction: selection or target changed during verification");
        return false;
    }
    pasteTextToActiveWindow(text, useClipboard, copyToClipboard,
                            restoreClipboard);
    return true;
}

SysWindowInfo nativeWindowInfoAtCursor()
{
    POINT pt;
    GetCursorPos(&pt);
    const HWND hwnd = WindowFromPoint(pt);
    if (!hwnd) {
        return {};
    }

    const HWND root = GetAncestor(hwnd, GA_ROOT);
    if (!root) {
        return {};
    }

    RECT rect = {};
    if (!GetWindowRect(root, &rect)) {
        return {};
    }

    wchar_t title[512] = {};
    GetWindowTextW(root, title, 512);

    SysWindowInfo info;
    info.wid = reinterpret_cast<WId>(root);
    info.title = QString::fromWCharArray(title);
    info.geometry = QRect(rect.left, rect.top, rect.right - rect.left,
                          rect.bottom - rect.top);
    return info;
}

} // namespace zenny
