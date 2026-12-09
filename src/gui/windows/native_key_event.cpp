#include "../hotkey_keys.h"

#include <QKeyEvent>
#include <QString>

#include <Windows.h>

namespace zenny
{

QString nativeSingleKeyName(const QKeyEvent *event)
{
    if (!event) {
        return {};
    }

    const quint32 nativeKey = event->nativeVirtualKey();
    const quint32 scanCode = event->nativeScanCode();

    switch (nativeKey) {
    case VK_LCONTROL:
        return QStringLiteral("LeftCtrl");
    case VK_RCONTROL:
        return QStringLiteral("RightCtrl");
    case VK_LMENU:
        return QStringLiteral("LeftAlt");
    case VK_RMENU:
        return QStringLiteral("RightAlt");
    case VK_LSHIFT:
        return QStringLiteral("LeftShift");
    case VK_RSHIFT:
        return QStringLiteral("RightShift");
    case VK_LWIN:
        return QStringLiteral("LeftWin");
    case VK_RWIN:
        return QStringLiteral("RightWin");
    default:
        break;
    }

    // Qt reports several modifier keys with a generic native virtual key.
    // The Windows scan code retains which key and left/right variant it was.
    if (nativeKey == VK_CONTROL) {
        if (scanCode == 0x1D) {
            return QStringLiteral("LeftCtrl");
        }
        if (scanCode == 0xE01D) {
            return QStringLiteral("RightCtrl");
        }
    }
    if (nativeKey == VK_MENU) {
        if (scanCode == 0x38) {
            return QStringLiteral("LeftAlt");
        }
        if (scanCode == 0xE038) {
            return QStringLiteral("RightAlt");
        }
    }
    if (nativeKey == VK_SHIFT) {
        if (scanCode == 0x2A) {
            return QStringLiteral("LeftShift");
        }
        if (scanCode == 0x36) {
            return QStringLiteral("RightShift");
        }
    }

    return {};
}

} // namespace zenny
