#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>

namespace zenny::core
{
struct DownloadOptions
{
    std::string url;
    std::filesystem::path destination;
    std::chrono::milliseconds timeout{600000};
    std::function<void(std::uint64_t, std::uint64_t)> progress;
    std::stop_token cancellation;
};

std::expected<void, std::string> downloadFile(const DownloadOptions &options);
} // namespace zenny::core
