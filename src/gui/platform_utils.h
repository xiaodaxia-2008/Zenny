#pragma once

#include <QString>
#include <QWindow>

namespace zenny
{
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

} // namespace zenny
