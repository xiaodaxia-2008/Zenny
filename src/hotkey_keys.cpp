#include "hotkey_keys.h"

namespace zenny
{

namespace
{

QString simplifiedKeyName(const QString &name)
{
    QString simplified = name.trimmed().toLower();
    simplified.remove(QLatin1Char(' '));
    simplified.remove(QLatin1Char('_'));
    simplified.remove(QLatin1Char('-'));
    return simplified;
}

} // namespace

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
    const QString simplified = simplifiedKeyName(name);
    if (simplified.isEmpty()) {
        return {};
    }

    if (simplified == QLatin1String("leftctrl") ||
        simplified == QLatin1String("leftcontrol") ||
        simplified == QLatin1String("lctrl") ||
        simplified == QLatin1String("lcontrol") ||
        simplified == QLatin1String("vklcontrol"))
    {
        return QStringLiteral("LeftCtrl");
    }
    if (simplified == QLatin1String("rightctrl") ||
        simplified == QLatin1String("rightcontrol") ||
        simplified == QLatin1String("rctrl") ||
        simplified == QLatin1String("rcontrol") ||
        simplified == QLatin1String("vkrcontrol"))
    {
        return QStringLiteral("RightCtrl");
    }
    if (simplified == QLatin1String("leftalt") ||
        simplified == QLatin1String("lalt") ||
        simplified == QLatin1String("leftmenu") ||
        simplified == QLatin1String("vklmenu"))
    {
        return QStringLiteral("LeftAlt");
    }
    if (simplified == QLatin1String("rightalt") ||
        simplified == QLatin1String("ralt") ||
        simplified == QLatin1String("rightmenu") ||
        simplified == QLatin1String("vkrmenu") ||
        simplified == QLatin1String("altgr"))
    {
        return QStringLiteral("RightAlt");
    }
    if (simplified == QLatin1String("leftshift") ||
        simplified == QLatin1String("lshift") ||
        simplified == QLatin1String("vklshift"))
    {
        return QStringLiteral("LeftShift");
    }
    if (simplified == QLatin1String("rightshift") ||
        simplified == QLatin1String("rshift") ||
        simplified == QLatin1String("vkrshift"))
    {
        return QStringLiteral("RightShift");
    }
    if (simplified == QLatin1String("leftwin") ||
        simplified == QLatin1String("leftwindows") ||
        simplified == QLatin1String("lwin") ||
        simplified == QLatin1String("vklwin") ||
        simplified == QLatin1String("leftmeta") ||
        simplified == QLatin1String("leftsuper"))
    {
        return QStringLiteral("LeftWin");
    }
    if (simplified == QLatin1String("rightwin") ||
        simplified == QLatin1String("rightwindows") ||
        simplified == QLatin1String("rwin") ||
        simplified == QLatin1String("vkrwin") ||
        simplified == QLatin1String("rightmeta") ||
        simplified == QLatin1String("rightsuper"))
    {
        return QStringLiteral("RightWin");
    }

    return {};
}

bool isSingleKeyName(const QString &name)
{
    return !canonicalSingleKeyName(name).isEmpty();
}

} // namespace zenny
