#include "core/app_data_dir.h"
#include "core/executable_path.h"
#include "core/service_runtime.h"

#include <CLI/CLI.hpp>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <mutex>
#include <streambuf>

namespace
{
volatile std::sig_atomic_t stopRequested = 0;

void requestStop(int)
{
    stopRequested = 1;
}

int parseOptions(int argc, char **argv, zenny::core::ServiceOptions &options)
{
    CLI::App app{"Zenny headless service"};
    std::string root = options.root.string();
    std::string modelsDir;
    std::string configFile;
    std::string historyFile;
    unsigned int port = options.port;
    auto *rootOption = app.add_option(
        "--root", root, "Installation/data root (auto-detected if omitted)");
    auto *models = app.add_option("--models-dir", modelsDir,
                                  "Model directory (default: ROOT/models)");
    auto *config =
        app.add_option("--config-file", configFile, "User config override");
    auto *history =
        app.add_option("--history-file", historyFile, "SQLite history file");
    app.add_option("--port", port, "Loopback HTTP port")
        ->check(CLI::Range(1U, 65535U));
    app.add_option("--host", options.listenAddress,
                   "Loopback listen address (default: 127.0.0.1)");
    app.add_option("--allow-origin", options.allowedOrigin,
                   "Allow browser requests from this exact origin");
    app.add_flag("--print-state", options.printState,
                 "Load and print public state, then exit");
    app.add_flag("--validate", options.validateOnly,
                 "Load configuration, then exit");
    app.add_flag("--no-hotkey", options.noHotkey,
                 "Disable global recording shortcut");
    app.set_version_flag("--version", "ZennyCLI " ZENNY_CLI_VERSION);
    try {
        app.parse(argc, argv);
    }
    catch (const CLI::ParseError &error) {
        return app.exit(error);
    }
    options.root = root;
    if (!*rootOption) {
        const auto hasRootMarkers = [](const std::filesystem::path &candidate) {
            std::error_code error;
            return std::filesystem::is_regular_file(
                       candidate / "resources/misc/config.json", error) ||
                   std::filesystem::is_directory(candidate / "models", error);
        };
        if (!hasRootMarkers(options.root)) {
            if (const auto executable = zenny::core::executablePath()) {
                const auto directory = executable->parent_path();
                if (hasRootMarkers(directory)) {
                    options.root = directory;
                }
                else if (hasRootMarkers(directory.parent_path() /
                                        "share/zenny"))
                {
                    options.root = directory.parent_path() / "share/zenny";
                }
            }
        }
    }
    if (*models) {
        options.modelsDir = modelsDir;
    }
    if (*config) {
        options.configFile = configFile;
    }
    if (*history) {
        options.historyFile = historyFile;
    }
    options.port = static_cast<unsigned short>(port);
    return -1;
}

class TimestampedLogTee final : public std::streambuf
{
public:
    TimestampedLogTee(std::streambuf *original, std::ofstream &file,
                      std::mutex &mutex, const char *level)
        : m_original(original), m_file(file), m_mutex(mutex), m_level(level)
    {
    }

protected:
    int overflow(int ch) override
    {
        if (ch == traits_type::eof()) {
            return traits_type::not_eof(ch);
        }
        const char c = static_cast<char>(ch);
        std::lock_guard lock(m_mutex);
        if (m_original) {
            m_original->sputc(c);
        }
        if (m_file.is_open()) {
            if (m_atLineStart) {
                writePrefix();
                m_atLineStart = false;
            }
            m_file.put(c);
            if (c == '\n') {
                m_atLineStart = true;
                m_file.flush();
            }
        }
        return ch;
    }

    int sync() override
    {
        std::lock_guard lock(m_mutex);
        const int origSync = m_original ? m_original->pubsync() : 0;
        if (m_file.is_open()) {
            m_file.flush();
        }
        return origSync;
    }

private:
    void writePrefix()
    {
        const auto now = std::chrono::floor<std::chrono::milliseconds>(
            std::chrono::system_clock::now());
        std::string timestamp;
        try {
            const auto local =
                std::chrono::zoned_time{std::chrono::current_zone(), now};
            timestamp = std::format("{:%Y-%m-%d %H:%M:%S}", local);
        }
        catch (...) {
            timestamp = std::format("{:%Y-%m-%d %H:%M:%S}", now);
        }
        const auto prefix = std::format("[{}] [{}] ", timestamp, m_level);
        m_file.write(prefix.data(),
                     static_cast<std::streamsize>(prefix.size()));
    }

    std::streambuf *m_original;
    std::ofstream &m_file;
    std::mutex &m_mutex;
    const char *m_level;
    bool m_atLineStart = true;
};

class ScopedFileLogging
{
public:
    explicit ScopedFileLogging(const std::filesystem::path &logPath)
    {
        std::error_code ec;
        std::filesystem::create_directories(logPath.parent_path(), ec);
        constexpr std::uintmax_t maxBytes = 5ULL * 1024ULL * 1024ULL;
        if (std::filesystem::is_regular_file(logPath, ec) &&
            std::filesystem::file_size(logPath, ec) >= maxBytes)
        {
            auto backup = logPath;
            backup.replace_extension(".1.log");
            std::filesystem::remove(backup, ec);
            std::filesystem::rename(logPath, backup, ec);
        }
        m_file.open(logPath, std::ios::app);
        if (m_file.is_open()) {
            m_origCout = std::cout.rdbuf();
            m_origCerr = std::cerr.rdbuf();
            m_coutTee = std::make_unique<TimestampedLogTee>(m_origCout, m_file,
                                                            m_mutex, "info");
            m_cerrTee = std::make_unique<TimestampedLogTee>(m_origCerr, m_file,
                                                            m_mutex, "error");
            std::cout.rdbuf(m_coutTee.get());
            std::cerr.rdbuf(m_cerrTee.get());
        }
    }

    ~ScopedFileLogging()
    {
        if (m_origCout) {
            std::cout.flush();
            std::cout.rdbuf(m_origCout);
        }
        if (m_origCerr) {
            std::cerr.flush();
            std::cerr.rdbuf(m_origCerr);
        }
    }

private:
    std::ofstream m_file;
    std::mutex m_mutex;
    std::streambuf *m_origCout = nullptr;
    std::streambuf *m_origCerr = nullptr;
    std::unique_ptr<TimestampedLogTee> m_coutTee;
    std::unique_ptr<TimestampedLogTee> m_cerrTee;
};

} // namespace

int main(int argc, char **argv)
{
    zenny::core::ServiceOptions options;
    options.version = ZENNY_CLI_VERSION;
    if (const int result = parseOptions(argc, argv, options); result >= 0) {
        return result;
    }
    std::unique_ptr<ScopedFileLogging> fileLogging;
    if (!options.validateOnly && !options.printState) {
        const auto logPath = zenny::core::appDataDir() / "zenny-cli.log";
        fileLogging = std::make_unique<ScopedFileLogging>(logPath);
        std::cout << "[zenny] Log file: " << logPath.string() << std::endl;
    }
    std::signal(SIGINT, requestStop);
    std::signal(SIGTERM, requestStop);
    return zenny::core::runService(options, [] { return stopRequested != 0; });
}
