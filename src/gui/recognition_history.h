#pragma once

#include <QDateTime>
#include <QString>
#include <QVector>

#include <memory>

namespace zenny::core
{
class RecognitionHistory;
}

namespace zenny
{

class RecognitionHistory
{
public:
    struct Entry
    {
        int id = 0;
        QString text;
        QDateTime createdAt;
    };

    RecognitionHistory();
    ~RecognitionHistory();

    void addEntry(const QString &text);
    void updateEntry(int id, const QString &text);
    void deleteEntry(int id);
    void clearAll();
    QVector<Entry> entries(int offset, int limit) const;
    QVector<Entry> allEntries() const;

private:
    std::unique_ptr<core::RecognitionHistory> m_db;
};

} // namespace zenny
