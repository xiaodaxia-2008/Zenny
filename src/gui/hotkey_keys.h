#pragma once

#include <QString>
#include <QStringList>

class QKeyEvent;

namespace zenny
{

/// Canonical names for keys which QKeySequence cannot represent by itself.
QStringList singleKeyNames();

/// Returns the canonical name when @p name denotes a supported single key.
QString canonicalSingleKeyName(const QString &name);

bool isSingleKeyName(const QString &name);

/// Returns the canonical single-key name for a platform key event, if any.
QString nativeSingleKeyName(const QKeyEvent *event);

} // namespace zenny
