#include "core/recognition_history.h"

#include <catch2/catch_test_macros.hpp>
#include <sqlite3.h>

#include <chrono>
#include <filesystem>

TEST_CASE("Recognition history shares the existing SQLite format", "[history]")
{
    const auto path =
        std::filesystem::temp_directory_path() /
        ("zenny-history-" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count())) /
        "history.db";
    std::filesystem::create_directories(path.parent_path());
    sqlite3 *legacy = nullptr;
    const auto utf8 = path.u8string();
    REQUIRE(sqlite3_open(reinterpret_cast<const char *>(utf8.c_str()),
                         &legacy) == SQLITE_OK);
    REQUIRE(sqlite3_exec(
                legacy,
                "CREATE TABLE recognitions (id INTEGER PRIMARY KEY "
                "AUTOINCREMENT, text TEXT NOT NULL, created_at TEXT NOT NULL);"
                "INSERT INTO recognitions (text,created_at) VALUES ('old "
                "entry','2025-01-02T03:04:05');",
                nullptr, nullptr, nullptr) == SQLITE_OK);
    REQUIRE(sqlite3_close(legacy) == SQLITE_OK);

    auto opened = zenny::core::RecognitionHistory::open(path);
    REQUIRE(opened);
    auto &history = **opened;
    REQUIRE(history.add("中文 'quoted'", "2026-12-09T12:00:00"));
    auto page = history.entries(0, 1);
    REQUIRE(page);
    REQUIRE(page->size() == 1);
    REQUIRE(page->front().text == "中文 'quoted'");
    const auto id = page->front().id;
    REQUIRE(history.update(id, "updated"));
    page = history.entries(0, 10);
    REQUIRE(page);
    REQUIRE(page->size() == 2);
    REQUIRE(page->at(0).text == "updated");
    REQUIRE(page->at(1).text == "old entry");
    REQUIRE(history.remove(id));
    REQUIRE(history.entries(0, 10)->size() == 1);
    REQUIRE_FALSE(history.entries(-1, 10));
    REQUIRE(history.clear());
    REQUIRE(history.entries(0, 10)->empty());
    opened->reset();
    std::filesystem::remove_all(path.parent_path());
}
