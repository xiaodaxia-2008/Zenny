#pragma once

#include <atomic>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>

namespace zenny::core
{
class ConfigStore;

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
    // Called on a request worker after a configuration update is persisted.
    std::function<void()> onConfigChanged;
    // Called on the recognition worker after a nonempty result is saved.
    std::function<void(const std::string &)> onTranscription;
    // When supplied, the host owns and has already loaded this shared store.
    std::shared_ptr<ConfigStore> configStore;
};

int runService(const ServiceOptions &options,
               const std::function<bool()> &stopRequested);

class ServiceRuntime final
{
public:
    ServiceRuntime() = default;
    ~ServiceRuntime();
    ServiceRuntime(const ServiceRuntime &) = delete;
    ServiceRuntime &operator=(const ServiceRuntime &) = delete;
    std::expected<void, std::string> start(ServiceOptions options);
    void stop();
    bool running() const;

private:
    std::atomic_bool m_stop = false;
    std::atomic_bool m_running = false;
    std::thread m_thread;
};
} // namespace zenny::core
