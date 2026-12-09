#include "core/archive.h"

#include <archive.h>
#include <archive_entry.h>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <fstream>
#include <string>

namespace
{
void makeArchive(const std::filesystem::path &path, const char *name)
{
    std::array<char, 8192> buffer{};
    size_t used = 0;
    auto *writer = archive_write_new();
    REQUIRE(writer);
    REQUIRE(archive_write_set_format_pax_restricted(writer) == ARCHIVE_OK);
    REQUIRE(archive_write_open_memory(writer, buffer.data(), buffer.size(),
                                      &used) == ARCHIVE_OK);
    auto *entry = archive_entry_new();
    REQUIRE(entry);
    archive_entry_set_pathname(entry, name);
    archive_entry_set_filetype(entry, AE_IFREG);
    archive_entry_set_perm(entry, 0644);
    archive_entry_set_size(entry, 5);
    REQUIRE(archive_write_header(writer, entry) == ARCHIVE_OK);
    REQUIRE(archive_write_data(writer, "hello", 5) == 5);
    archive_entry_free(entry);
    REQUIRE(archive_write_close(writer) == ARCHIVE_OK);
    REQUIRE(archive_write_free(writer) == ARCHIVE_OK);
    std::ofstream file(path, std::ios::binary);
    file.write(buffer.data(), used);
    REQUIRE(file.good());
}
} // namespace

TEST_CASE("Archive extraction rejects traversal and preserves file data",
          "[archive]")
{
    const auto root =
        std::filesystem::temp_directory_path() /
        ("zenny-archive-" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    const auto input = root / "model.tar";
    makeArchive(input, "model/sub/file.txt");
    REQUIRE(zenny::core::extractArchive(input, root / "destination"));
    std::ifstream file(root / "destination/model/sub/file.txt",
                       std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(file)), {});
    REQUIRE(text == "hello");
    file.close();
    makeArchive(input, "../escape.txt");
    REQUIRE_FALSE(zenny::core::extractArchive(input, root / "destination"));
    REQUIRE_FALSE(std::filesystem::exists(root / "escape.txt"));
    std::filesystem::remove_all(root);
}
