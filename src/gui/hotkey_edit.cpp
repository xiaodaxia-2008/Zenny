#include "hotkey_edit.h"
#include "hotkey_keys.h"

#include <QKeyCombination>
#include <QKeyEvent>
#include <QKeySequence>

namespace zenny
{

namespace
{

bool isModifierOnlyKey(int key)
{
    switch (key) {
    case Qt::Key_Shift:
    case Qt::Key_Control:
    case Qt::Key_Meta:
    case Qt::Key_Alt:
    case Qt::Key_AltGr:
    case Qt::Key_Super_L:
    case Qt::Key_Super_R:
    case Qt::Key_Hyper_L:
    case Qt::Key_Hyper_R:
        return true;
    default:
        return false;
    }
}

} // namespace

HotkeyEdit::HotkeyEdit(QWidget *parent) : QLineEdit(parent)
{
    setReadOnly(true);
    setClearButtonEnabled(true);
    setMinimumHeight(34);
    setStyleSheet(QStringLiteral(
        "QLineEdit { background: palette(base); color: palette(text); "
        "border: 1px solid palette(mid); border-radius: 4px; padding: 4px 8px; "
        "}"
        "QLineEdit:focus { border: 2px solid palette(highlight); }"));
}

QString HotkeyEdit::hotkeyString() const
{
    return text().trimmed();
}

void HotkeyEdit::setHotkeyString(const QString &hotkey)
{
    const QString trimmed = hotkey.trimmed();
    if (trimmed.isEmpty()) {
        clear();
        return;
    }

    const QString customKey = canonicalSingleKeyName(trimmed);
    if (!customKey.isEmpty()) {
        setText(customKey);
        return;
    }

    const QKeySequence sequence(trimmed);
    const QString normalized =
        sequence.toString(QKeySequence::NativeText).trimmed();
    setText(normalized.isEmpty() ? trimmed : normalized);
}

void HotkeyEdit::keyPressEvent(QKeyEvent *event)
{
    event->accept();
    if (event->isAutoRepeat()) {
        return;
    }

    const QString customKey = nativeSingleKeyName(event);
    if (!customKey.isEmpty()) {
        setText(customKey);
        return;
    }

    const int key = event->key();
    if (key == Qt::Key_unknown || isModifierOnlyKey(key)) {
        return;
    }

    const QKeyCombination combination(event->modifiers(),
                                      static_cast<Qt::Key>(key));
    const QKeySequence sequence(combination);
    const QString hotkey =
        sequence.toString(QKeySequence::NativeText).trimmed();
    if (!hotkey.isEmpty()) {
        setText(hotkey);
    }
}

void HotkeyEdit::keyReleaseEvent(QKeyEvent *event)
{
    event->accept();
}

} // namespace zenny
