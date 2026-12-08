#include "../single_key_hotkey.h"

#include <QKeyEvent>

namespace zenny
{

SingleKeyHotkey::SingleKeyHotkey(QObject *parent) : QObject(parent)
{
}

SingleKeyHotkey::~SingleKeyHotkey()
{
    unregister();
}

bool SingleKeyHotkey::registerKey(const QString &name)
{
    Q_UNUSED(name);
    m_registered = false;
    return false;
}

void SingleKeyHotkey::unregister()
{
    m_registered = false;
}

bool SingleKeyHotkey::isRegistered() const
{
    return m_registered;
}

QString nativeSingleKeyName(const QKeyEvent *event)
{
    Q_UNUSED(event);
    return {};
}

} // namespace zenny
