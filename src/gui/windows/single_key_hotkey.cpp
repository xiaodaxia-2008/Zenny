#include "../single_key_hotkey.h"
#include "../hotkey_keys.h"

#include <QMetaObject>

namespace zenny
{
SingleKeyHotkey::SingleKeyHotkey(QObject *parent)
    : QObject(parent), m_backend(core::createDesktopHotkey())
{
}

SingleKeyHotkey::~SingleKeyHotkey()
{
    unregister();
}

bool SingleKeyHotkey::registerKey(const QString &name)
{
    unregister();
    const auto canonical = canonicalSingleKeyName(name);
    if (canonical.isEmpty() || !m_backend) {
        return false;
    }
    m_registered = m_backend
                       ->start(canonical.toStdString(),
                               [this] {
                                   QMetaObject::invokeMethod(
                                       this, [this] { emit activated(); },
                                       Qt::QueuedConnection);
                               })
                       .has_value();
    return m_registered;
}

void SingleKeyHotkey::unregister()
{
    if (m_backend) {
        m_backend->stop();
    }
    m_registered = false;
}

bool SingleKeyHotkey::isRegistered() const
{
    return m_registered;
}
} // namespace zenny
