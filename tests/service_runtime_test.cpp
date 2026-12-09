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
    std::promise<unsigned short> listening;
    auto ready = listening.get_future();
    zenny::core::ServiceOptions options;
    options.root = root;
    options.port = 0;
    options.noHotkey = true;
    options.onListening = [&](unsigned short port) {
        listening.set_value(port);
    };
    zenny::core::ServiceRuntime runtime;
    if (!runtime.start(options) || runtime.start(options)) {
        return 4;
    }
    if (ready.wait_for(std::chrono::seconds(15)) != std::future_status::ready) {
        runtime.stop();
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
    runtime.stop();
    runtime.stop();
    if (!ok || runtime.running()) {
        return 3;
    }
    options.listenAddress = "0.0.0.0";
    options.onListening = {};
    if (runtime.start(options) || runtime.running()) {
        return 5;
    }
    boost::asio::io_context occupiedContext;
    boost::asio::ip::tcp::acceptor occupied(occupiedContext);
    occupied.open(boost::asio::ip::tcp::v4());
    occupied.bind({boost::asio::ip::make_address("127.0.0.1"), 0});
    occupied.listen();
    options.listenAddress = "127.0.0.1";
    options.port = occupied.local_endpoint().port();
    if (runtime.start(options) || runtime.running()) {
        return 6;
    }
    return 0;
}
