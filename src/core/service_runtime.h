#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace zenny::core
{
struct ServiceOptions
{
    std::filesystem::path root = std::filesystem::current_path();
    std::optional<std::filesystem::path> modelsDir;
    std::optional<std::filesystem::path> configFile;
    std::optional<std::filesystem::path> historyFile;
    std::string listenAddress = "127.0.0.1";
    unsigned short port = 8767;
    bool printState = false;
    bool validateOnly = false;
    bool noHotkey = false;
    std::string version;
    std::function<void(unsigned short)> onListening;
};

int runService(const ServiceOptions &options,
               const std::function<bool()> &stopRequested);
} // namespace zenny::core
