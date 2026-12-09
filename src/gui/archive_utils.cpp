#include "archive_utils.h"

#include "../core/archive.h"

#include <QCoreApplication>
#include <QEventLoop>

namespace zenny
{
std::expected<void, QString> extractArchive(const QString &archivePath,
                                            const QString &destDir)
{
    const auto result = core::extractArchive(
        std::filesystem::u8path(archivePath.toUtf8().constData()),
        std::filesystem::u8path(destDir.toUtf8().constData()), [] {
            QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        });
    if (!result) {
        return std::unexpected(QString::fromUtf8(result.error()));
    }
    return {};
}
} // namespace zenny
