#pragma once

#include "../core/desktop_hotkey.h"
#include <QObject>

namespace zenny
{

/// A global hotkey which may consist of a single key (including modifiers).
class SingleKeyHotkey final : public QObject
{
    Q_OBJECT

public:
    explicit SingleKeyHotkey(QObject *parent = nullptr);
    ~SingleKeyHotkey() override;

    bool registerKey(const QString &name);
    void unregister();
    bool isRegistered() const;

signals:
    void activated();

private:
    bool m_registered = false;
    std::unique_ptr<core::DesktopHotkey> m_backend;
};

} // namespace zenny
