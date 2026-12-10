#include "core/executable_path.h"
#include "core/service_runtime.h"

#include <CLI/CLI.hpp>
#include <csignal>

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

} // namespace

int main(int argc, char **argv)
{
    zenny::core::ServiceOptions options;
    options.version = ZENNY_CLI_VERSION;
    if (const int result = parseOptions(argc, argv, options); result >= 0) {
        return result;
    }
    std::signal(SIGINT, requestStop);
    std::signal(SIGTERM, requestStop);
    return zenny::core::runService(options, [] { return stopRequested != 0; });
}
