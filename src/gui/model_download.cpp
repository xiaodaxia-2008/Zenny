#include "model_download.h"
#include "../core/download.h"
#include "logging.h"
#include "utils.h"
#include "archive_utils.h"

#include <QCoreApplication>
#include <QCoro/QCoroFuture>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QPointer>
#include <QTemporaryDir>
#include <QUrl>
#include <QtConcurrent/QtConcurrentRun>

namespace zenny
{

QString asrModelLabel(const AsrPreset &m)
{
    auto langLabel = [](const QString &c) -> QString {
        if (c == QLatin1StringView("zh")) {
            return QStringLiteral("CN");
        }
        if (c == QLatin1StringView("en")) {
            return QStringLiteral("EN");
        }
        if (c == QLatin1StringView("zh,en")) {
            return QStringLiteral("CN/EN");
        }
        if (c == QLatin1StringView("multilingual")) {
            return QCoreApplication::translate("ModelDownload", "Multilingual");
        }
        if (c == QLatin1StringView("system")) {
            return {};
        }
        return c;
    };

    return QStringLiteral("%1 - %2 - %3")
        .arg(QString::fromStdString(m.name),
             m.streamingSupport
                 ? QCoreApplication::translate("ModelDownload", "Real-time")
                 : QCoreApplication::translate("ModelDownload", "Offline"),
             langLabel(QString::fromStdString(m.languages)));
}

bool isModelInstalled(const std::string &modelDirName,
                      const std::map<std::string, std::string> &files)
{
    if (modelDirName.empty()) {
        return false;
    }

    const auto checkDir = [&](const QString &baseDir) -> bool {
        const QString modelDir = QDir(baseDir).filePath(
            QStringLiteral("models/%1")
                .arg(QString::fromStdString(modelDirName)));
        if (!QFileInfo(modelDir).isDir()) {
            return false;
        }
        for (const auto &[key, relative] : files) {
            const QFileInfo fi(
                QDir(modelDir).filePath(QString::fromStdString(relative)));
            if (!fi.exists()) {
                return false;
            }
        }
        return true;
    };

    // Check binary directory first (bundled with installation),
    // then fall back to user data directory (downloaded at runtime).
    const QString exeDir = QCoreApplication::applicationDirPath();
    if (checkDir(exeDir)) {
        return true;
    }
    if (checkDir(appDataDir())) {
        return true;
    }

    SPDLOG_INFO("Model not found in binary dir nor data dir: {}", modelDirName);
    return false;
}

QCoro::Task<std::expected<void, QString>>
downloadModelArchive(const QString &modelLabel, const QString &url,
                     const QString &serviceName)
{
    if (url.isEmpty()) {
        co_return std::unexpected(QCoreApplication::translate(
            "ModelDownload", "Model preset is invalid."));
    }

    QDir modelRoot(QDir(appDataDir()).filePath(QStringLiteral("models")));
    if (!modelRoot.exists() && !modelRoot.mkpath(QStringLiteral("."))) {
        co_return std::unexpected(QCoreApplication::translate(
            "ModelDownload", "Failed to create model cache directory."));
    }

    QTemporaryDir temporary(
        modelRoot.filePath(QStringLiteral(".download-XXXXXX")));
    if (!temporary.isValid()) {
        co_return std::unexpected(
            QStringLiteral("Failed to create temporary download directory."));
    }
    const QString archivePath =
        temporary.filePath(QStringLiteral("model.archive"));

    const auto download =
        co_await QtConcurrent::run([address = url.toUtf8().toStdString(),
                                    destination = std::filesystem::u8path(
                                        archivePath.toUtf8().constData()),
                                    modelLabel, serviceName] {
            int lastPct = -1;
            core::DownloadOptions options{address, destination};
            options.progress = [modelLabel, serviceName,
                                &lastPct](std::uint64_t received,
                                          std::uint64_t total) {
                const int pct = static_cast<int>(100.0 * received / total);
                if (pct == lastPct) {
                    return;
                }
                lastPct = pct;
                QMetaObject::invokeMethod(
                    QCoreApplication::instance(),
                    [modelLabel, serviceName, pct] {
                        STATUSBAR_INFO("{}",
                                       QCoreApplication::translate(
                                           "ModelDownload",
                                           "Downloading %1 model: %2 … %3%")
                                           .arg(serviceName, modelLabel)
                                           .arg(pct));
                    },
                    Qt::QueuedConnection);
            };
            return core::downloadFile(options);
        });
    if (!download) {
        co_return std::unexpected(QString::fromUtf8(download.error()));
    }

    STATUSBAR_INFO("{}", QCoreApplication::translate("ModelDownload",
                                                     "Extracting %1 model: %2")
                             .arg(serviceName, modelLabel));
    auto extractResult = extractArchive(archivePath, modelRoot.absolutePath());
    QFile::remove(archivePath);
    if (!extractResult) {
        co_return std::unexpected(extractResult.error());
    }

    co_return std::expected<void, QString>{};
}

} // namespace zenny
