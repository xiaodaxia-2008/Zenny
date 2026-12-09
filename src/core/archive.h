#pragma once

#include <expected>
#include <filesystem>
#include <functional>
#include <string>

namespace zenny::core
{
std::expected<void, std::string>
extractArchive(const std::filesystem::path &archivePath,
               const std::filesystem::path &destination,
               const std::function<void()> &entryCompleted = {});
} // namespace zenny::core
