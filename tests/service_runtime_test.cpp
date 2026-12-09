#include "core/service_runtime.h"
#include <atomic>
#include <boost/asio.hpp>
#include <chrono>
#include <filesystem>
#include <future>
#include <thread>

int main(int argc, char **argv)
{
    if (argc != 2) {
        return 1;
    }
    const auto root =
        std::filesystem::temp_directory_path() /
        ("zenny-runtime-test-" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));

    struct Cleanup
    {
        std::filesystem::path path;

        ~Cleanup()
        {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } cleanup{root};

    std::filesystem::create_directories(root / "resources/misc");
    std::filesystem::copy_file(std::filesystem::path(argv[1]) /
                                   "resources/misc/config.json",
                               root / "resources/misc/config.json");
    std::atomic_bool stop = false;
    std::promise<unsigned short> listening;
    auto ready = listening.get_future();
    zenny::core::ServiceOptions options;
    options.root = root;
    options.port = 0;
    options.noHotkey = true;
    options.onListening = [&](unsigned short port) {
        listening.set_value(port);
    };
    int result = -1;
    std::thread worker([&] {
        result = zenny::core::runService(options, [&] { return stop.load(); });
    });
    if (ready.wait_for(std::chrono::seconds(15)) != std::future_status::ready) {
        stop = true;
        worker.join();
        return 2;
    }
    const auto port = ready.get();
    bool ok = false;
    try {
        boost::asio::io_context io;
        boost::asio::ip::tcp::socket socket(io);
        socket.connect({boost::asio::ip::make_address("127.0.0.1"), port});
        const auto request =
            "GET /health HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) +
            "\r\n\r\n";
        boost::asio::write(socket, boost::asio::buffer(request));
        char data[128]{};
        const auto size = socket.read_some(boost::asio::buffer(data));
        ok = std::string_view(data, size).starts_with("HTTP/1.1 200");
    }
    catch (...) {
    }
    stop = true;
    worker.join();
    return ok && result == 0 ? 0 : 3;
}
