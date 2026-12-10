#pragma once
#include <cstdint>
#include <expected>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace zenny::core
{
struct ModelInstallRequest
{
    std::string id;
    std::string url;
    std::string directory;
    std::filesystem::path modelsRoot;
    std::vector<std::string> requiredFiles;
};

struct ModelInstallStatus
{
    bool running = false;
    std::string id;
    std::uint64_t received = 0;
    std::uint64_t total = 0;
    std::string phase;
    std::string error;
};

class ModelInstaller final
{
public:
    ~ModelInstaller();
    std::expected<void, std::string> start(ModelInstallRequest request);
    ModelInstallStatus status() const;
    void cancel();

private:
    std::mutex m_control;
    mutable std::mutex m_mutex;
    ModelInstallStatus m_status;
    std::jthread m_worker;
};
} // namespace zenny::core
