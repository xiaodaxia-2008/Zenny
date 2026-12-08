#pragma once

#include <QRect>
#include <QString>
#include <QWindow>

namespace zenny
{
struct SysWindowInfo
{
    WId wid;        // Qt 的 Window ID (其实就是 HWND)
    QString title;  // 窗口标题
    QRect geometry; // 窗口矩形坐标
};

/// Prevents an overlay window from activating when it is shown or clicked.
void configureNonActivatingOverlay(WId windowId);

/// Pastes text into the currently active input field.
/// Falls back from clipboard-based paste to key event injection when needed.
void pasteTextToActiveWindow(const QString &text, bool useClipboard,
                             bool copyToClipboard, bool restoreClipboard);

struct SelectedTextSnapshot
{
    QString text;
    quintptr window = 0;
    quintptr focus = 0;
    quint64 inputGeneration = 0;
};

/// Copies the existing selection, without selecting additional text.
SelectedTextSnapshot readSelectedText();

/// Replaces the selection only if the target and user input have not changed.
bool replaceSelectedText(const SelectedTextSnapshot &selection,
                         const QString &text, bool useClipboard,
                         bool copyToClipboard, bool restoreClipboard);

SysWindowInfo nativeWindowInfoAtCursor();

} // namespace zenny
