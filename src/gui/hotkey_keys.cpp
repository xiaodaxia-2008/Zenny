#include "hotkey_keys.h"
#include "../core/desktop_hotkey.h"

namespace zenny
{

QStringList singleKeyNames()
{
    return {
        QStringLiteral("LeftCtrl"),  QStringLiteral("RightCtrl"),
        QStringLiteral("LeftAlt"),   QStringLiteral("RightAlt"),
        QStringLiteral("LeftShift"), QStringLiteral("RightShift"),
        QStringLiteral("LeftWin"),   QStringLiteral("RightWin"),
    };
}

QString canonicalSingleKeyName(const QString &name)
{
    return QString::fromStdString(
        core::canonicalSingleKeyName(name.trimmed().toUtf8().toStdString()));
}

bool isSingleKeyName(const QString &name)
{
    return !canonicalSingleKeyName(name).isEmpty();
}

} // namespace zenny
