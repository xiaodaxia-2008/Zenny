#include "../single_key_hotkey.h"
#include "../hotkey_keys.h"

#include <QList>
#include <QMetaObject>
#include <QSet>

#include <Windows.h>

namespace zenny
{

namespace
{

struct Registration
{
    SingleKeyHotkey *instance;
    quint32 virtualKey;
};

QList<Registration> s_registrations;
QSet<SingleKeyHotkey *> s_pressed;
HHOOK s_hook = nullptr;

QList<SingleKeyHotkey *> matchingInstances(quint32 virtualKey)
{
    QList<SingleKeyHotkey *> result;
    for (const Registration &registration : s_registrations) {
        if (registration.virtualKey == virtualKey) {
            result.append(registration.instance);
        }
    }
    return result;
}

void dispatchKeyDown(quint32 virtualKey)
{
    const QList<SingleKeyHotkey *> matching = matchingInstances(virtualKey);
    for (SingleKeyHotkey *instance : matching) {
        if (s_pressed.contains(instance)) {
            continue;
        }
        s_pressed.insert(instance);
        QMetaObject::invokeMethod(instance, "activated", Qt::QueuedConnection);
    }
}

void dispatchKeyUp(quint32 virtualKey)
{
    const QList<SingleKeyHotkey *> matching = matchingInstances(virtualKey);
    for (SingleKeyHotkey *instance : matching) {
        s_pressed.remove(instance);
    }
}

LRESULT CALLBACK singleKeyHotkeyProc(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode == HC_ACTION) {
        const auto *keyboard = reinterpret_cast<KBDLLHOOKSTRUCT *>(lParam);
        if ((keyboard->flags & LLKHF_INJECTED) != 0) {
            return CallNextHookEx(s_hook, nCode, wParam, lParam);
        }
        const quint32 virtualKey = static_cast<quint32>(keyboard->vkCode);
        const bool keyDown = wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN;
        const bool keyUp = wParam == WM_KEYUP || wParam == WM_SYSKEYUP;

        if (keyDown) {
            dispatchKeyDown(virtualKey);
        }
        else if (keyUp) {
            dispatchKeyUp(virtualKey);
        }
    }

    return CallNextHookEx(s_hook, nCode, wParam, lParam);
}

bool ensureHook()
{
    if (s_hook) {
        return true;
    }

    s_hook = SetWindowsHookExW(WH_KEYBOARD_LL, singleKeyHotkeyProc,
                               GetModuleHandleW(nullptr), 0);
    return s_hook != nullptr;
}

void releaseHookIfIdle()
{
    if (!s_registrations.isEmpty()) {
        return;
    }

    if (s_hook) {
        UnhookWindowsHookEx(s_hook);
        s_hook = nullptr;
    }
    s_pressed.clear();
}

void removeRegistration(SingleKeyHotkey *instance)
{
    s_registrations.removeIf([instance](const Registration &registration) {
        return registration.instance == instance;
    });
    s_pressed.remove(instance);
}

quint32 virtualKeyForSingleKeyName(const QString &canonicalName)
{
    if (canonicalName == QStringLiteral("LeftCtrl")) {
        return VK_LCONTROL;
    }
    if (canonicalName == QStringLiteral("RightCtrl")) {
        return VK_RCONTROL;
    }
    if (canonicalName == QStringLiteral("LeftAlt")) {
        return VK_LMENU;
    }
    if (canonicalName == QStringLiteral("RightAlt")) {
        return VK_RMENU;
    }
    if (canonicalName == QStringLiteral("LeftShift")) {
        return VK_LSHIFT;
    }
    if (canonicalName == QStringLiteral("RightShift")) {
        return VK_RSHIFT;
    }
    if (canonicalName == QStringLiteral("LeftWin")) {
        return VK_LWIN;
    }
    if (canonicalName == QStringLiteral("RightWin")) {
        return VK_RWIN;
    }
    return 0;
}

} // namespace

SingleKeyHotkey::SingleKeyHotkey(QObject *parent) : QObject(parent)
{
}

SingleKeyHotkey::~SingleKeyHotkey()
{
    unregister();
}

bool SingleKeyHotkey::registerKey(const QString &name)
{
    unregister();

    const QString canonicalName = canonicalSingleKeyName(name);
    const quint32 virtualKey = virtualKeyForSingleKeyName(canonicalName);
    if (virtualKey == 0) {
        return false;
    }

    s_registrations.append({this, virtualKey});
    if (!ensureHook()) {
        removeRegistration(this);
        releaseHookIfIdle();
        return false;
    }

    m_registered = true;
    if ((GetAsyncKeyState(static_cast<int>(virtualKey)) & 0x8000) != 0) {
        s_pressed.insert(this);
    }
    return true;
}

void SingleKeyHotkey::unregister()
{
    m_registered = false;
    removeRegistration(this);
    releaseHookIfIdle();
}

bool SingleKeyHotkey::isRegistered() const
{
    return m_registered;
}

} // namespace zenny
