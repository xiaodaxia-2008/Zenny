#include "utils.h"

#include <QDir>
#include <QStandardPaths>

namespace zenny
{
QString appDataDir()
{
    const QString overridePath = qEnvironmentVariable("ZENNY_DATA_DIR");
    if (!overridePath.isEmpty()) {
        return QDir(overridePath).absolutePath();
    }
    QString base =
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) {
        return QDir::current().filePath(".ZennyData");
    }
    return base;
}

} // namespace zenny
