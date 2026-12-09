#include "archive.h"

#include <archive.h>
#include <archive_entry.h>

#include <array>
#include <fstream>
#include <memory>
#include <string_view>

namespace zenny::core
{
namespace
{
struct Input
{
    std::ifstream stream;
    std::array<char, 65536> buffer{};
};

la_ssize_t readBlock(archive *reader, void *context, const void **buffer)
{
    auto &input = *static_cast<Input *>(context);
    input.stream.read(input.buffer.data(), input.buffer.size());
    const auto count = input.stream.gcount();
    if (input.stream.bad()) {
        archive_set_error(reader, 0, "Cannot read archive");
        return -1;
    }
    *buffer = input.buffer.data();
    return count;
}

std::string archiveError(archive *reader)
{
    const char *message = archive_error_string(reader);
    return message ? message : "Archive operation failed";
}

std::expected<std::filesystem::path, std::string> safePath(const char *name)
{
    if (!name || !*name) {
        return std::unexpected("Empty archive entry name");
    }
    const std::string_view value(name);
    if (value.front() == '/' || value.find('\\') != value.npos ||
        value.find(':') != value.npos)
    {
        return std::unexpected("Unsafe archive entry path");
    }
    const auto path = std::filesystem::u8path(value);
    for (const auto &component : path) {
        if (component == "..") {
            return std::unexpected("Unsafe archive entry path");
        }
    }
    return path.lexically_normal();
}

std::expected<void, std::string>
ensureDirectory(const std::filesystem::path &root,
                const std::filesystem::path &relative)
{
    auto current = root;
    std::error_code ec;
    for (const auto &part : relative) {
        if (part == "." || part.empty()) {
            continue;
        }
        current /= part;
        const auto status = std::filesystem::symlink_status(current, ec);
        if (ec && ec != std::errc::no_such_file_or_directory) {
            return std::unexpected(ec.message());
        }
        if (std::filesystem::is_symlink(status)) {
            return std::unexpected(
                "Archive destination contains a symbolic link");
        }
        ec.clear();
        std::filesystem::create_directory(current, ec);
        if (ec || !std::filesystem::is_directory(current)) {
            return std::unexpected(
                ec ? ec.message() : "Archive destination is not a directory");
        }
    }
    return {};
}
} // namespace

std::expected<void, std::string>
extractArchive(const std::filesystem::path &archivePath,
               const std::filesystem::path &destination,
               const std::function<void()> &entryCompleted)
{
    std::error_code ec;
    std::filesystem::create_directories(destination, ec);
    if (ec) {
        return std::unexpected(ec.message());
    }
    const auto root = std::filesystem::canonical(destination, ec);
    if (ec) {
        return std::unexpected(ec.message());
    }
    Input input;
    input.stream.open(archivePath, std::ios::binary);
    if (!input.stream) {
        return std::unexpected("Cannot open archive");
    }
    std::unique_ptr<archive, decltype(&archive_read_free)> reader(
        archive_read_new(), archive_read_free);
    if (!reader) {
        return std::unexpected("Cannot create archive reader");
    }
    archive_read_support_filter_all(reader.get());
    archive_read_support_format_all(reader.get());
    if (archive_read_open(reader.get(), &input, nullptr, readBlock, nullptr) !=
        ARCHIVE_OK)
    {
        return std::unexpected(archiveError(reader.get()));
    }
    archive_entry *entry = nullptr;
    int status;
    while ((status = archive_read_next_header(reader.get(), &entry)) ==
           ARCHIVE_OK)
    {
        const char *name = archive_entry_pathname_utf8(entry);
        if (!name) {
            name = archive_entry_pathname(entry);
        }
        const auto relative = safePath(name);
        if (!relative) {
            return std::unexpected(relative.error());
        }
        const auto type = archive_entry_filetype(entry);
        if (type == AE_IFDIR) {
            if (auto created = ensureDirectory(root, *relative); !created) {
                return created;
            }
            continue;
        }
        if (type != AE_IFREG || archive_entry_hardlink(entry)) {
            continue;
        }
        if (*relative == ".") {
            return std::unexpected("Invalid archive filename");
        }
        if (auto created = ensureDirectory(root, relative->parent_path());
            !created)
        {
            return created;
        }
        const auto outputPath = root / *relative;
        const auto outputStatus =
            std::filesystem::symlink_status(outputPath, ec);
        if (ec && ec != std::errc::no_such_file_or_directory) {
            return std::unexpected(ec.message());
        }
        if (std::filesystem::is_symlink(outputStatus)) {
            return std::unexpected("Archive destination is a symbolic link");
        }
        std::ofstream output(outputPath, std::ios::binary | std::ios::trunc);
        if (!output) {
            return std::unexpected("Cannot write archive entry");
        }
        const void *buffer = nullptr;
        size_t size = 0;
        la_int64_t offset = 0;
        int readStatus;
        while ((readStatus = archive_read_data_block(
                    reader.get(), &buffer, &size, &offset)) == ARCHIVE_OK)
        {
            if (offset < 0) {
                return std::unexpected("Invalid archive data offset");
            }
            output.seekp(offset);
            output.write(static_cast<const char *>(buffer),
                         static_cast<std::streamsize>(size));
            if (!output) {
                return std::unexpected("Cannot write archive entry");
            }
        }
        if (readStatus != ARCHIVE_EOF) {
            return std::unexpected(archiveError(reader.get()));
        }
        output.close();
        if (!output) {
            return std::unexpected("Cannot finish archive entry");
        }
        if (entryCompleted) {
            entryCompleted();
        }
    }
    if (status != ARCHIVE_EOF) {
        return std::unexpected(archiveError(reader.get()));
    }
    return {};
}
} // namespace zenny::core
