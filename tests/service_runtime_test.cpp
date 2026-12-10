#include "core/config_store.h"
#include "core/service_runtime.h"
#include <atomic>
#include <boost/asio.hpp>
#include <boost/beast.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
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
    options.modelsDir = std::filesystem::path(argv[1]) / "models";
    std::promise<std::string> transcription;
    auto transcript = transcription.get_future();
    options.onTranscription = [&](const std::string &text) {
        transcription.set_value(text);
    };
    options.transcribeAudio = [](std::span<const std::uint8_t> audio)
        -> std::expected<zenny::core::ServiceTranscription, std::string> {
        if (audio.size() != 3) {
            return std::unexpected("invalid test audio");
        }
        return zenny::core::ServiceTranscription{"host result", 1.25, "zh"};
    };
    auto sharedStore = std::make_shared<zenny::core::ConfigStore>(
        root / "resources/misc/config.json", root / "shared/config.json");
    std::string error;
    if (!sharedStore->load(error)) {
        return 7;
    }
    if (!sharedStore->applyPatch({{"theme", "dark"}}, error)) {
        return 8;
    }
    options.configStore = sharedStore;
    std::atomic_int notifications = 0;
    options.onConfigChanged = [&] { ++notifications; };
    std::atomic_int hostUpdates = 0;
    options.applyConfigPatch =
        [&](const nlohmann::json &patch) -> zenny::core::ApiResult {
        ++hostUpdates;
        std::string message;
        if (!sharedStore->applyPatch(patch, message)) {
            return std::unexpected(message);
        }
        return zenny::core::ApiResponse{"updated", sharedStore->state()};
    };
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
        const auto request = "GET /api/state HTTP/1.1\r\nHost: 127.0.0.1:" +
                             std::to_string(port) + "\r\n\r\n";
        boost::asio::write(socket, boost::asio::buffer(request));
        boost::beast::flat_buffer buffer;
        boost::beast::http::response<boost::beast::http::string_body> response;
        boost::beast::http::read(socket, buffer, response);
        ok = response.result() == boost::beast::http::status::ok &&
             nlohmann::json::parse(response.body()).at("data").at("theme") ==
                 "dark";
        boost::asio::ip::tcp::socket update(io);
        update.connect({boost::asio::ip::make_address("127.0.0.1"), port});
        const std::string body = R"({"theme":"light"})";
        const auto updateRequest =
            "POST /api/config HTTP/1.1\r\nHost: 127.0.0.1:" +
            std::to_string(port) +
            "\r\nContent-Type: application/json\r\nContent-Length: " +
            std::to_string(body.size()) + "\r\n\r\n" + body;
        boost::asio::write(update, boost::asio::buffer(updateRequest));
        boost::beast::flat_buffer updateBuffer;
        boost::beast::http::response<boost::beast::http::string_body>
            updateResponse;
        boost::beast::http::read(update, updateBuffer, updateResponse);
        ok = ok && updateResponse.result() == boost::beast::http::status::ok &&
             sharedStore->state().at("theme") == "light" && hostUpdates == 1 &&
             notifications == 0;
        const auto wav = *options.modelsDir /
                         "sherpa-onnx-sense-voice-zh-en-ja-ko-yue-int8-"
                         "2024-07-17/test_wavs/zh.wav";
        if (std::filesystem::exists(wav)) {
            std::ifstream input(wav, std::ios::binary);
            const std::string audio((std::istreambuf_iterator<char>(input)),
                                    {});
            boost::asio::ip::tcp::socket speech(io);
            speech.connect({boost::asio::ip::make_address("127.0.0.1"), port});
            const auto speechRequest =
                "POST /api/transcribe HTTP/1.1\r\nHost: 127.0.0.1:" +
                std::to_string(port) +
                "\r\nContent-Type: audio/wav\r\nContent-Length: " +
                std::to_string(audio.size()) + "\r\n\r\n" + audio;
            boost::asio::write(speech, boost::asio::buffer(speechRequest));
            boost::beast::flat_buffer speechBuffer;
            boost::beast::http::response<boost::beast::http::string_body>
                speechResponse;
            boost::beast::http::read(speech, speechBuffer, speechResponse);
            const auto text = nlohmann::json::parse(speechResponse.body())
                                  .at("text")
                                  .get<std::string>();
            ok = ok &&
                 speechResponse.result() == boost::beast::http::status::ok &&
                 !text.empty() &&
                 transcript.wait_for(std::chrono::seconds(5)) ==
                     std::future_status::ready &&
                 transcript.get() == text;
        }
        boost::asio::ip::tcp::socket hostSpeech(io);
        hostSpeech.connect({boost::asio::ip::make_address("127.0.0.1"), port});
        const std::string multipart =
            "--test\r\nContent-Disposition: form-data; name=\"file\"; "
            "filename=\"a.wav\"\r\n\r\nabc\r\n--test\r\nContent-Disposition: "
            "form-data; "
            "name=\"response_format\"\r\n\r\nverbose_json\r\n--test--\r\n";
        const auto hostRequest =
            "POST /v1/audio/transcriptions HTTP/1.1\r\nHost: 127.0.0.1:" +
            std::to_string(port) +
            "\r\nContent-Type: multipart/form-data; "
            "boundary=test\r\nContent-Length: " +
            std::to_string(multipart.size()) + "\r\n\r\n" + multipart;
        boost::asio::write(hostSpeech, boost::asio::buffer(hostRequest));
        boost::beast::flat_buffer hostBuffer;
        boost::beast::http::response<boost::beast::http::string_body>
            hostResponse;
        boost::beast::http::read(hostSpeech, hostBuffer, hostResponse);
        const auto hostJson = nlohmann::json::parse(hostResponse.body());
        ok = ok && hostResponse.result() == boost::beast::http::status::ok &&
             hostJson.at("text") == "host result" &&
             hostJson.at("language") == "zh" && hostJson.at("duration") == 1.25;
    }
    catch (...) {
    }
    runtime.stop();
    runtime.stop();
    if (!ok || runtime.running()) {
        return 3;
    }
    if (sharedStore->state().at("theme") != "light") {
        return 9;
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
