#include "recognition_history.h"

#include "../core/recognition_history.h"
#include "logging.h"
#include "utils.h"

#include <QDir>
#include <limits>

namespace zenny
{
RecognitionHistory::RecognitionHistory()
{
    const QString path =
        QDir(appDataDir()).filePath(QStringLiteral("history.db"));
    auto history = core::RecognitionHistory::open(
        std::filesystem::u8path(path.toUtf8().constData()));
    if (!history) {
        SPDLOG_ERROR("Failed to open history db: {}", history.error());
        return;
    }
    m_db = std::move(*history);
}

RecognitionHistory::~RecognitionHistory() = default;

void RecognitionHistory::addEntry(const QString &text)
{
    const auto trimmed = text.trimmed();
    if (!m_db || trimmed.isEmpty()) {
        return;
    }
    const auto result = m_db->add(
        trimmed.toUtf8().toStdString(),
        QDateTime::currentDateTime().toString(Qt::ISODate).toStdString());
    if (!result) {
        SPDLOG_ERROR("Failed to insert history: {}", result.error());
    }
}

void RecognitionHistory::updateEntry(int id, const QString &text)
{
    if (m_db) {
        const auto result =
            m_db->update(id, text.trimmed().toUtf8().toStdString());
        if (!result) {
            SPDLOG_ERROR("Failed to update history entry {}: {}", id,
                         result.error());
        }
    }
}

void RecognitionHistory::deleteEntry(int id)
{
    if (m_db) {
        const auto result = m_db->remove(id);
        if (!result) {
            SPDLOG_ERROR("Failed to delete history entry {}: {}", id,
                         result.error());
        }
    }
}

void RecognitionHistory::clearAll()
{
    if (m_db) {
        const auto result = m_db->clear();
        if (!result) {
            SPDLOG_ERROR("Failed to clear history: {}", result.error());
        }
    }
}

QVector<RecognitionHistory::Entry> RecognitionHistory::entries(int offset,
                                                               int limit) const
{
    QVector<Entry> output;
    if (!m_db || offset < 0 || limit <= 0) {
        return output;
    }
    const auto entries = m_db->entries(offset, limit);
    if (!entries) {
        SPDLOG_ERROR("Failed to load history: {}", entries.error());
        return output;
    }
    for (const auto &entry : *entries) {
        output.append({entry.id, QString::fromUtf8(entry.text),
                       QDateTime::fromString(QString::fromUtf8(entry.createdAt),
                                             Qt::ISODate)});
    }
    return output;
}

QVector<RecognitionHistory::Entry> RecognitionHistory::allEntries() const
{
    return entries(0, std::numeric_limits<int>::max());
}
} // namespace zenny
