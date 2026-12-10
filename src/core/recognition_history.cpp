#include "recognition_history.h"

#include <sqlite3.h>

#include <mutex>

namespace zenny::core
{
namespace
{
struct Statement
{
    sqlite3_stmt *value = nullptr;

    ~Statement()
    {
        sqlite3_finalize(value);
    }
};

std::unexpected<std::string> error(sqlite3 *db)
{
    return std::unexpected(std::string(sqlite3_errmsg(db)));
}

int bindText(sqlite3_stmt *statement, int index, std::string_view text)
{
    return sqlite3_bind_text64(statement, index,
                               text.empty() ? "" : text.data(), text.size(),
                               SQLITE_TRANSIENT, SQLITE_UTF8);
}
} // namespace

struct RecognitionHistory::Impl
{
    sqlite3 *db = nullptr;
    mutable std::mutex mutex;

    ~Impl()
    {
        sqlite3_close(db);
    }
};

RecognitionHistory::RecognitionHistory() : m_impl(std::make_unique<Impl>())
{
}

RecognitionHistory::~RecognitionHistory() = default;

std::expected<std::unique_ptr<RecognitionHistory>, std::string>
RecognitionHistory::open(const std::filesystem::path &path)
{
    std::error_code ec;
    if (!path.parent_path().empty()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            return std::unexpected(ec.message());
        }
    }
    auto result = std::unique_ptr<RecognitionHistory>(new RecognitionHistory);
    const auto utf8 = path.u8string();
    if (sqlite3_open_v2(
            reinterpret_cast<const char *>(utf8.c_str()), &result->m_impl->db,
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
            nullptr) != SQLITE_OK)
    {
        return error(result->m_impl->db);
    }
    sqlite3_busy_timeout(result->m_impl->db, 5000);
    if (sqlite3_exec(
            result->m_impl->db,
            "CREATE TABLE IF NOT EXISTS recognitions ("
            "id INTEGER PRIMARY KEY AUTOINCREMENT, text TEXT NOT NULL, "
            "created_at TEXT NOT NULL)",
            nullptr, nullptr, nullptr) != SQLITE_OK)
    {
        return error(result->m_impl->db);
    }
    return result;
}

std::expected<void, std::string>
RecognitionHistory::add(std::string_view text, std::string_view createdAt)
{
    std::scoped_lock lock(m_impl->mutex);
    Statement statement;
    auto *db = m_impl->db;
    if (sqlite3_prepare_v2(
            db, "INSERT INTO recognitions (text, created_at) VALUES (?, ?)", -1,
            &statement.value, nullptr) != SQLITE_OK ||
        bindText(statement.value, 1, text) != SQLITE_OK ||
        bindText(statement.value, 2, createdAt) != SQLITE_OK ||
        sqlite3_step(statement.value) != SQLITE_DONE)
    {
        return error(db);
    }
    return {};
}

std::expected<void, std::string>
RecognitionHistory::update(int id, std::string_view text)
{
    std::scoped_lock lock(m_impl->mutex);
    Statement statement;
    auto *db = m_impl->db;
    if (sqlite3_prepare_v2(db, "UPDATE recognitions SET text = ? WHERE id = ?",
                           -1, &statement.value, nullptr) != SQLITE_OK ||
        bindText(statement.value, 1, text) != SQLITE_OK ||
        sqlite3_bind_int(statement.value, 2, id) != SQLITE_OK ||
        sqlite3_step(statement.value) != SQLITE_DONE)
    {
        return error(db);
    }
    return {};
}

std::expected<void, std::string> RecognitionHistory::remove(int id)
{
    std::scoped_lock lock(m_impl->mutex);
    Statement statement;
    auto *db = m_impl->db;
    if (sqlite3_prepare_v2(db, "DELETE FROM recognitions WHERE id = ?", -1,
                           &statement.value, nullptr) != SQLITE_OK ||
        sqlite3_bind_int(statement.value, 1, id) != SQLITE_OK ||
        sqlite3_step(statement.value) != SQLITE_DONE)
    {
        return error(db);
    }
    return {};
}

std::expected<void, std::string> RecognitionHistory::clear()
{
    std::scoped_lock lock(m_impl->mutex);
    if (sqlite3_exec(m_impl->db, "DELETE FROM recognitions", nullptr, nullptr,
                     nullptr) != SQLITE_OK)
    {
        return error(m_impl->db);
    }
    return {};
}

std::expected<std::vector<HistoryEntry>, std::string>
RecognitionHistory::entries(int offset, int limit) const
{
    return search({}, offset, limit);
}

std::expected<std::vector<HistoryEntry>, std::string>
RecognitionHistory::search(std::string_view query, int offset, int limit) const
{
    if (offset < 0 || limit <= 0) {
        return std::unexpected("Invalid history pagination");
    }
    std::scoped_lock lock(m_impl->mutex);
    Statement statement;
    auto *db = m_impl->db;
    const char *sql = query.empty()
                          ? "SELECT id, text, created_at FROM recognitions "
                            "ORDER BY id DESC LIMIT ? OFFSET ?"
                          : "SELECT id, text, created_at FROM recognitions "
                            "WHERE instr(lower(text), lower(?)) > 0 "
                            "ORDER BY id DESC LIMIT ? OFFSET ?";
    if (sqlite3_prepare_v2(db, sql, -1, &statement.value, nullptr) != SQLITE_OK)
    {
        return error(db);
    }
    int paramIndex = 1;
    if (!query.empty()) {
        if (sqlite3_bind_text(statement.value, paramIndex++, query.data(),
                              static_cast<int>(query.size()),
                              SQLITE_TRANSIENT) != SQLITE_OK)
        {
            return error(db);
        }
    }
    if (sqlite3_bind_int(statement.value, paramIndex++, limit) != SQLITE_OK ||
        sqlite3_bind_int(statement.value, paramIndex++, offset) != SQLITE_OK)
    {
        return error(db);
    }
    std::vector<HistoryEntry> result;
    int status;
    while ((status = sqlite3_step(statement.value)) == SQLITE_ROW) {
        const auto text = reinterpret_cast<const char *>(
            sqlite3_column_text(statement.value, 1));
        const auto date = reinterpret_cast<const char *>(
            sqlite3_column_text(statement.value, 2));
        result.push_back(
            {sqlite3_column_int(statement.value, 0),
             std::string(text, sqlite3_column_bytes(statement.value, 1)),
             std::string(date, sqlite3_column_bytes(statement.value, 2))});
    }
    if (status != SQLITE_DONE) {
        return error(db);
    }
    return result;
}
} // namespace zenny::core
