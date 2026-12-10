#include "core/config_store.h"
#include "core/platform_services.h"
#include "core/service_runtime.h"
#include "core/wav_decoder.h"
#include <atomic>
#include <boost/asio.hpp>
#include <boost/beast.hpp>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <thread>

class TestCapture final : public zenny::core::AudioCapture
{
public:
    std::error_code start(int rate, int channels, Samples samples) override
    {
        if (rate != 16000 || channels != 1) {
            return std::make_error_code(std::errc::invalid_argument);
        }
        const std::array<std::int16_t, 2> audio{123, -456};
        samples(audio);
        return {};
    }

    void stop() override
    {
    }
};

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
    options.createAudioCapture = [] { return std::make_unique<TestCapture>(); };
    std::atomic_bool recordingReserved = false;
    options.recordingReservation = zenny::core::ServiceRecordingReservation{
        [&](std::stop_token) -> std::expected<void, std::string> {
            if (recordingReserved.exchange(true)) {
                return std::unexpected("busy");
            }
            return {};
        },
        [&] { recordingReserved = false; }};
    std::atomic_int streamCancels = 0;
    options.streamingRecognizer = zenny::core::ServiceStreamingRecognizer{
        [](std::stop_token) -> std::expected<void, std::string> { return {}; },
        [](std::span<const std::uint8_t> pcm,
           std::stop_token) -> std::expected<std::string, std::string> {
            return pcm.size() == 4 ? "partial" : "unexpected";
        },
        [](std::stop_token) -> std::expected<std::string, std::string> {
            return "final";
        },
        [&] { ++streamCancels; }};
    options.allowedOrigin = "http://localhost:3000";
    options.modelsDir = std::filesystem::path(argv[1]) / "models";
    std::promise<std::string> transcription;
    auto transcript = transcription.get_future();
    std::atomic_int transcriptionCount = 0;
    options.onTranscription = [&](const std::string &text) {
        if (++transcriptionCount == 1) {
            transcription.set_value(text);
        }
    };
    options.transcribeAudio = [](std::span<const std::uint8_t> audio,
                                 std::stop_token)
        -> std::expected<zenny::core::ServiceTranscription, std::string> {
        if (audio.size() != 3) {
            const auto wav = zenny::core::decodePcm16Wav(audio);
            if (wav && wav->sampleRate == 16000 && wav->channels == 1 &&
                wav->samples.size() == 4)
            {
                return zenny::core::ServiceTranscription{"recorded host result",
                                                         0, ""};
            }
            return std::unexpected("invalid test audio");
        }
        return zenny::core::ServiceTranscription{"host result", 1.25, "zh"};
    };
    options.recognizeImage = [](std::span<const std::uint8_t> data,
                                std::stop_token)
        -> std::expected<zenny::core::PpOcrResult, std::string> {
        if (data.size() != 3) {
            return std::unexpected("invalid image");
        }
        return zenny::core::PpOcrResult{"host OCR", {}, 12, 34};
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
    options.applyConfigPatch = [&](const nlohmann::json &patch,
                                   std::stop_token) -> zenny::core::ApiResult {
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
        boost::asio::ip::tcp::socket browser(io);
        browser.connect({boost::asio::ip::make_address("127.0.0.1"), port});
        const auto preflight =
            "OPTIONS /api/config HTTP/1.1\r\nHost: 127.0.0.1:" +
            std::to_string(port) +
            "\r\nOrigin: "
            "http://localhost:3000\r\nAccess-Control-Request-Method: "
            "POST\r\n\r\n";
        boost::asio::write(browser, boost::asio::buffer(preflight));
        boost::beast::flat_buffer browserBuffer;
        boost::beast::http::response<boost::beast::http::string_body>
            browserResponse;
        boost::beast::http::read(browser, browserBuffer, browserResponse);
        ok = ok &&
             browserResponse.result() ==
                 boost::beast::http::status::no_content &&
             browserResponse
                     [boost::beast::http::field::access_control_allow_origin] ==
                 "http://localhost:3000";
        boost::asio::ip::tcp::socket update(io);
        update.connect({boost::asio::ip::make_address("127.0.0.1"), port});
        const std::string body = R"({"theme":"light"})";
        const auto updateRequest =
            "POST /api/config HTTP/1.1\r\nHost: 127.0.0.1:" +
            std::to_string(port) +
            "\r\nOrigin: http://localhost:3000\r\nContent-Type: "
            "application/json\r\nContent-Length: " +
            std::to_string(body.size()) + "\r\n\r\n" + body;
        boost::asio::write(update, boost::asio::buffer(updateRequest));
        boost::beast::flat_buffer updateBuffer;
        boost::beast::http::response<boost::beast::http::string_body>
            updateResponse;
        boost::beast::http::read(update, updateBuffer, updateResponse);
        ok = ok && updateResponse.result() == boost::beast::http::status::ok &&
             updateResponse
                     [boost::beast::http::field::access_control_allow_origin] ==
                 "http://localhost:3000" &&
             sharedStore->state().at("theme") == "light" && hostUpdates == 1 &&
             notifications == 0;
        boost::asio::ip::tcp::socket denied(io);
        denied.connect({boost::asio::ip::make_address("127.0.0.1"), port});
        const auto deniedRequest =
            "POST /api/config HTTP/1.1\r\nHost: 127.0.0.1:" +
            std::to_string(port) +
            "\r\nOrigin: http://evil.example\r\nContent-Type: "
            "application/json\r\nContent-Length: " +
            std::to_string(body.size()) + "\r\n\r\n" + body;
        boost::asio::write(denied, boost::asio::buffer(deniedRequest));
        boost::beast::flat_buffer deniedBuffer;
        boost::beast::http::response<boost::beast::http::string_body>
            deniedResponse;
        boost::beast::http::read(denied, deniedBuffer, deniedResponse);
        ok = ok &&
             deniedResponse.result() == boost::beast::http::status::forbidden &&
             hostUpdates == 1;
        {
            const std::string audio = "abc";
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
                 text == "host result" &&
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
        boost::asio::ip::tcp::socket failedSpeech(io);
        failedSpeech.connect(
            {boost::asio::ip::make_address("127.0.0.1"), port});
        const std::string badMultipart =
            "--test\r\nContent-Disposition: form-data; name=\"file\"; "
            "filename=\"a.wav\"\r\n\r\na\r\n--test--\r\n";
        const auto failedRequest =
            "POST /v1/audio/transcriptions HTTP/1.1\r\nHost: 127.0.0.1:" +
            std::to_string(port) +
            "\r\nContent-Type: multipart/form-data; "
            "boundary=test\r\nContent-Length: " +
            std::to_string(badMultipart.size()) + "\r\n\r\n" + badMultipart;
        boost::asio::write(failedSpeech, boost::asio::buffer(failedRequest));
        boost::beast::flat_buffer failedBuffer;
        boost::beast::http::response<boost::beast::http::string_body>
            failedResponse;
        boost::beast::http::read(failedSpeech, failedBuffer, failedResponse);
        ok = ok &&
             failedResponse.result() ==
                 boost::beast::http::status::internal_server_error &&
             nlohmann::json::parse(failedResponse.body())
                     .at("error")
                     .at("message") == "invalid test audio";
        boost::asio::ip::tcp::socket imageSocket(io);
        imageSocket.connect({boost::asio::ip::make_address("127.0.0.1"), port});
        const auto imageRequest =
            "POST /api/ocr HTTP/1.1\r\nHost: 127.0.0.1:" +
            std::to_string(port) +
            "\r\nContent-Type: image/png\r\nContent-Length: 3\r\n\r\nabc";
        boost::asio::write(imageSocket, boost::asio::buffer(imageRequest));
        boost::beast::flat_buffer imageBuffer;
        boost::beast::http::response<boost::beast::http::string_body>
            imageResponse;
        boost::beast::http::read(imageSocket, imageBuffer, imageResponse);
        ok = ok && imageResponse.result() == boost::beast::http::status::ok &&
             nlohmann::json::parse(imageResponse.body()).at("text") ==
                 "host OCR";
        for (const auto *path : {"/api/recording/start", "/api/recording/stop"})
        {
            boost::asio::ip::tcp::socket recorder(io);
            recorder.connect(
                {boost::asio::ip::make_address("127.0.0.1"), port});
            const auto message =
                std::string("POST ") + path +
                " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) +
                "\r\nContent-Length: 0\r\n\r\n";
            boost::asio::write(recorder, boost::asio::buffer(message));
            boost::beast::flat_buffer recorderBuffer;
            boost::beast::http::response<boost::beast::http::string_body>
                recorderResponse;
            boost::beast::http::read(recorder, recorderBuffer,
                                     recorderResponse);
            const auto parsed = nlohmann::json::parse(recorderResponse.body());
            ok = ok &&
                 recorderResponse.result() == boost::beast::http::status::ok &&
                 parsed.at("success") == true;
            if (std::string_view(path).ends_with("stop")) {
                ok = ok && parsed.at("text") == "recorded host result" &&
                     !recordingReserved;
            }
            else {
                ok = ok && recordingReserved;
            }
        }
        const auto streamRequest = [&](std::string_view path,
                                       std::string body) {
            boost::asio::ip::tcp::socket stream(io);
            stream.connect({boost::asio::ip::make_address("127.0.0.1"), port});
            const auto message =
                std::string("POST ") + std::string(path) +
                " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) +
                "\r\nContent-Type: "
                "application/octet-stream\r\nContent-Length: " +
                std::to_string(body.size()) + "\r\n\r\n" + body;
            boost::asio::write(stream, boost::asio::buffer(message));
            boost::beast::flat_buffer streamBuffer;
            boost::beast::http::response<boost::beast::http::string_body>
                response;
            boost::beast::http::read(stream, streamBuffer, response);
            return nlohmann::json::parse(response.body());
        };
        auto provider = sharedStore->updateLlmProvider(
            {"http://127.0.0.1:1/chat", "test", std::nullopt});
        std::string modeError;
        ok = ok && provider.has_value() &&
             sharedStore->applyPatch({{"activeMode", "asr_llm"}}, modeError);
        ok = ok &&
             streamRequest("/api/recording/start", "").at("success") == true;
        const auto fallback = streamRequest("/api/recording/stop", "");
        ok = ok && fallback.at("success") == true &&
             fallback.at("text") == "recorded host result";
        boost::asio::ip::tcp::acceptor mock(
            io, {boost::asio::ip::address_v4::loopback(), 0});
        mock.non_blocking(true);
        const auto mockPort = mock.local_endpoint().port();
        std::thread llm([&] {
            boost::asio::ip::tcp::socket peer(io);
            boost::system::error_code error;
            for (int i = 0; i < 500; ++i) {
                mock.accept(peer, error);
                if (!error) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if (error) {
                return;
            }
            boost::beast::flat_buffer data;
            boost::beast::http::request<boost::beast::http::string_body>
                request;
            boost::beast::http::read(peer, data, request, error);
            if (error) {
                return;
            }
            boost::beast::http::response<boost::beast::http::string_body>
                response{boost::beast::http::status::ok, 11};
            response.body() =
                R"({"choices":[{"message":{"content":"polished recording"}}]})";
            response.prepare_payload();
            boost::beast::http::write(peer, response, error);
        });
        const auto mockUpdate = sharedStore->updateLlmProvider(
            {"http://127.0.0.1:" + std::to_string(mockPort) + "/chat", "test",
             std::nullopt});
        const auto started = streamRequest("/api/recording/start", "");
        const auto polished = streamRequest("/api/recording/stop", "");
        llm.join();
        ok = ok && mockUpdate.has_value() && started.at("success") == true &&
             polished.at("text") == "polished recording";
        ok = ok &&
             sharedStore->applyPatch({{"activeMode", "asr_only"}}, modeError);
        ok = ok &&
             streamRequest("/api/transcribe/stream/start", "").at("success") ==
                 true;
        ok = ok &&
             streamRequest("/api/recording/start", "").at("success") == true &&
             recordingReserved;
        ok = ok &&
             streamRequest("/api/transcribe/stream/audio", "abcd").at("text") ==
                 "partial";
        ok = ok &&
             streamRequest("/api/transcribe/stream/finish", "").at("text") ==
                 "final";
        ok = ok &&
             streamRequest("/api/transcribe/stream/start", "").at("success") ==
                 true;
        ok = ok &&
             streamRequest("/api/transcribe/stream/cancel", "").at("success") ==
                 true &&
             streamCancels == 1;
        ok = ok &&
             streamRequest("/api/transcribe/stream/start", "").at("success") ==
                 true;
    }
    catch (...) {
    }
    runtime.stop();
    runtime.stop();
    if (!ok || runtime.running() || streamCancels != 2 || recordingReserved) {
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
    occupied.close();
    options.port = 0;
    std::promise<unsigned short> secondListening;
    auto secondReady = secondListening.get_future();
    options.onListening = [&](unsigned short boundPort) {
        secondListening.set_value(boundPort);
    };
    std::promise<void> entered;
    auto requestEntered = entered.get_future();
    options.transcribeAudio = [&](std::span<const std::uint8_t>,
                                  std::stop_token token)
        -> std::expected<zenny::core::ServiceTranscription, std::string> {
        entered.set_value();
        std::mutex mutex;
        std::condition_variable_any condition;
        std::unique_lock lock(mutex);
        condition.wait(lock, token, [] { return false; });
        return std::unexpected("cancelled");
    };
    if (!runtime.start(options)) {
        return 10;
    }
    const auto secondPort = secondReady.get();
    boost::asio::io_context io;
    boost::asio::ip::tcp::socket pending(io);
    pending.connect({boost::asio::ip::make_address("127.0.0.1"), secondPort});
    const auto pendingRequest =
        "POST /api/transcribe HTTP/1.1\r\nHost: 127.0.0.1:" +
        std::to_string(secondPort) +
        "\r\nContent-Type: audio/wav\r\nContent-Length: 3\r\n\r\nabc";
    boost::asio::write(pending, boost::asio::buffer(pendingRequest));
    if (requestEntered.wait_for(std::chrono::seconds(5)) !=
        std::future_status::ready)
    {
        runtime.stop();
        return 11;
    }
    runtime.stop();
    std::promise<unsigned short> thirdListening;
    auto thirdReady = thirdListening.get_future();
    std::promise<void> configEntered;
    auto configReady = configEntered.get_future();
    options.onListening = [&](unsigned short boundPort) {
        thirdListening.set_value(boundPort);
    };
    options.applyConfigPatch =
        [&](const nlohmann::json &,
            std::stop_token token) -> zenny::core::ApiResult {
        configEntered.set_value();
        std::mutex mutex;
        std::condition_variable_any condition;
        std::unique_lock lock(mutex);
        condition.wait(lock, token, [] { return false; });
        return std::unexpected("cancelled");
    };
    if (!runtime.start(options)) {
        return 12;
    }
    const auto thirdPort = thirdReady.get();
    boost::asio::ip::tcp::socket pendingConfig(io);
    pendingConfig.connect(
        {boost::asio::ip::make_address("127.0.0.1"), thirdPort});
    const std::string configBody = R"({"theme":"dark"})";
    const auto configRequest =
        "POST /api/config HTTP/1.1\r\nHost: 127.0.0.1:" +
        std::to_string(thirdPort) +
        "\r\nContent-Type: application/json\r\nContent-Length: " +
        std::to_string(configBody.size()) + "\r\n\r\n" + configBody;
    boost::asio::write(pendingConfig, boost::asio::buffer(configRequest));
    if (configReady.wait_for(std::chrono::seconds(5)) !=
        std::future_status::ready)
    {
        runtime.stop();
        return 13;
    }
    runtime.stop();
    return 0;
}
