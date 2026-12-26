#include "service_runtime.h"
#include "asr_config_json.h"
#include "core/app_data_dir.h"
#include "core/application_api.h"
#include "core/asr_service.h"
#include "core/audio_decode.h"
#include "core/audio_segmentation.h"
#include "core/config_store.h"
#include "core/desktop_hotkey.h"
#include "core/desktop_text_input.h"
#include "core/edge_tts.h"
#include "core/ffmpeg_decode.h"
#include "core/http_client.h"
#include "core/http_request_parser.h"
#include "core/llm_service.h"
#include "core/model_installer.h"
#include "core/multipart.h"
#include "core/ocr_service.h"
#include "core/recognition_history.h"
#include "core/recording_overlay.h"
#include "core/recording_service.h"
#include "core/screen_capture.h"
#include "core/screen_recorder.h"
#include "core/screenshot.h"
#include "core/selection_revision.h"
#include "core/socket_cloexec.h"
#include "core/speaker_embedding.h"
#include "core/speech_recognizer.h"
#include "core/system_tray.h"
#include "core/text_filter.h"
#include "core/tts_service.h"
#include "core/video_editor.h"
#include "core/voice_overlay.h"
#include "core/wake_word_service.h"
#include "core/wav_encoder.h"
#include "default_config_json.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <boost/asio.hpp>
#include <boost/beast.hpp>
#include <cctype>
#include <chrono>
#include <csignal>
#include <format>
#include <future>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <spdlog/spdlog.h>
#include <thread>
#include <utf8proc.h>
#include <vector>

namespace beast = boost::beast;
namespace http = beast::http;
using tcp = boost::asio::ip::tcp;
using zenny::core::isJsonContentType;

namespace
{
class HostServiceError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

struct IdleSocketClose
{
};

// Keep the OCR/UIA context useful: an English-only context on a Chinese screen
// extracts nothing, so fall back to the full terminology extractor.
std::expected<std::string, std::string> filterContextText(std::string text,
                                                          bool englishOnly)
{
    if (englishOnly) {
        auto words = zenny::core::extractEnglishWords(text);
        if (!words.empty()) {
            return words;
        }
    }
    return zenny::core::extractOcrWords(text);
}
} // namespace

int zenny::core::runService(const ServiceOptions &options,
                            const std::function<bool()> &stopRequested)
{
    const auto defaultUserConfigPath = [&options] {
        std::error_code dirError;
        const auto legacyDir = options.root / "zenny-data";
        if (std::filesystem::is_directory(legacyDir, dirError)) {
            return legacyDir / "config.json";
        }
        return zenny::core::appDataDir() / "config.json";
    };
    const auto resolvedConfigPath =
        options.configFile.value_or(defaultUserConfigPath());
    std::error_code configExistsError;
    const bool firstLaunch =
        !std::filesystem::exists(resolvedConfigPath, configExistsError);
    std::string error;
    auto storeOwner = options.configStore;
    if (!storeOwner) {
        const auto defaultsPath = options.root / "resources/misc/config.json";
        std::error_code fileError;
        if (std::filesystem::is_regular_file(defaultsPath, fileError)) {
            storeOwner = std::make_shared<zenny::core::ConfigStore>(
                defaultsPath, resolvedConfigPath);
        }
        else {
            storeOwner = std::make_shared<zenny::core::ConfigStore>(
                nlohmann::json::parse(zenny::core::kDefaultConfigJson),
                resolvedConfigPath);
        }
        if (!storeOwner->load(error)) {
            spdlog::error("{}", error);
            return 1;
        }
    }
    auto &store = *storeOwner;
    const auto notifyConfigChanged = [&options] {
        if (options.onConfigChanged) {
            try {
                options.onConfigChanged();
            }
            catch (const std::exception &error) {
                spdlog::error("configuration notification failed: {}",
                              error.what());
            }
        }
    };

    zenny::core::ApplicationApi api(
        [&store] { return store.state(); },
        [&store, &options, &notifyConfigChanged](const nlohmann::json &patch) {
            if (options.applyConfigPatch) {
                return options.applyConfigPatch(patch, options.cancellation);
            }
            std::string message;
            const bool ok = store.applyPatch(patch, message);
            if (!ok) {
                return zenny::core::ApiResult(std::unexpected(message));
            }
            notifyConfigChanged();
            return zenny::core::ApiResult(
                zenny::core::ApiResponse{message, store.state()});
        },
        [&store, &options, &notifyConfigChanged] {
            if (options.resetConfig) {
                return options.resetConfig(options.cancellation);
            }
            std::string message;
            const bool ok = store.reset(message);
            if (!ok) {
                return zenny::core::ApiResult(std::unexpected(message));
            }
            notifyConfigChanged();
            return zenny::core::ApiResult(
                zenny::core::ApiResponse{message, store.state()});
        });

    try {
        if (options.streamingRecognizer &&
            (!options.streamingRecognizer->start ||
             !options.streamingRecognizer->accept ||
             !options.streamingRecognizer->finish ||
             !options.streamingRecognizer->cancel))
        {
            throw std::invalid_argument("incomplete host streaming recognizer");
        }
        if (options.recordingReservation &&
            (!options.recordingReservation->acquire ||
             !options.recordingReservation->release))
        {
            throw std::invalid_argument(
                "incomplete host recording reservation");
        }
        if (options.allowedOrigin &&
            (!(options.allowedOrigin->starts_with("http://") ||
               options.allowedOrigin->starts_with("https://")) ||
             options.allowedOrigin->find_first_of(
                 " \t\r\n/?#@*", options.allowedOrigin->find("://") + 3) !=
                 std::string::npos ||
             options.allowedOrigin->size() <=
                 options.allowedOrigin->find("://") + 3))
        {
            throw std::invalid_argument("invalid allowed browser origin");
        }
        const auto configPath = resolvedConfigPath;
        const auto historyPath = options.historyFile.value_or(
            configPath.parent_path() / "history.db");
        auto history = zenny::core::RecognitionHistory::open(historyPath);
        if (!history) {
            throw std::runtime_error("Cannot open history: " + history.error());
        }
        api.setSearchHistory(
            [&history](const nlohmann::json &args) -> zenny::core::ApiResult {
                const auto query = args.is_object()
                                       ? args.value("query", std::string{})
                                       : std::string{};
                const int offset =
                    args.is_object() ? args.value("offset", 0) : 0;
                const int limit =
                    args.is_object() ? args.value("limit", 50) : 50;
                if (offset < 0 || limit < 1 || limit > 200) {
                    return std::unexpected(
                        "offset must be >= 0 and limit must be 1..200");
                }
                auto entries = (*history)->search(query, offset, limit);
                if (!entries) {
                    return std::unexpected(entries.error());
                }
                auto rows = nlohmann::json::array();
                for (const auto &entry : *entries) {
                    rows.push_back({{"id", entry.id},
                                    {"text", entry.text},
                                    {"createdAt", entry.createdAt}});
                }
                const auto count = rows.size();
                return zenny::core::ApiResponse{"Recognition history entries",
                                                {{"entries", std::move(rows)},
                                                 {"count", count},
                                                 {"query", query},
                                                 {"offset", offset}}};
            });
        const auto saveHistory = [&](const std::string &text) {
            if (text.empty()) {
                return;
            }
            const auto now = std::chrono::floor<std::chrono::seconds>(
                std::chrono::system_clock::now());
            const auto saved =
                (*history)->add(text, std::format("{:%FT%TZ}", now));
            if (!saved) {
                spdlog::error("history: {}", saved.error());
            }
            if (options.onTranscription) {
                try {
                    options.onTranscription(text);
                }
                catch (const std::exception &error) {
                    spdlog::error("transcription notification failed: {}",
                                  error.what());
                }
            }
        };
        boost::asio::io_context context;
        const auto address =
            boost::asio::ip::make_address(options.listenAddress);
        if (!address.is_loopback()) {
            throw std::invalid_argument(
                "service listen address must be loopback");
        }
        tcp::acceptor acceptor(context);
        const tcp::endpoint endpoint(address, options.port);
        acceptor.open(endpoint.protocol());
        // Keep the listening socket out of spawned helpers (wl-copy and
        // friends daemonize and would otherwise hold the port after exit).
        setCloseOnExec(acceptor.native_handle());
        // Reuse the port while previous connections sit in TIME_WAIT; without
        // this a quick restart can fail to bind with "address already in use".
        acceptor.set_option(boost::asio::socket_base::reuse_address(true));
        acceptor.bind(endpoint);
        acceptor.listen();
        const auto actualPort = acceptor.local_endpoint().port();
        std::counting_semaphore<32> requestSlots(32);
        acceptor.non_blocking(true);
        const std::string allowedHost =
            (address.is_v6() ? "[" + address.to_string() + "]"
                             : address.to_string()) +
            ":" + std::to_string(actualPort);
        const std::string allowedLocalhost =
            "localhost:" + std::to_string(actualPort);

        struct Worker
        {
            std::thread thread;
            std::shared_ptr<std::atomic_bool> finished;
        };

        std::vector<Worker> workers;
        std::mutex asrMutex;
        std::atomic_bool asrLoaded{false};
        zenny::core::CprHttpClient asrHttpClient;
        std::unique_ptr<zenny::core::SpeechRecognizer> asrService;
        bool hostStreamActive = false;
        std::size_t hostStreamBytes = 0;
        nlohmann::json asrConfig;
        auto ensureAsr = [&]() -> zenny::core::SpeechRecognizer & {
            const auto config = store.document();
            const auto &settings = config.at("settings");
            const auto id = settings.at("asrProviderId").get<std::string>();
            const auto &preset = config.at("asrPresets").at(id);
            const nlohmann::json signature = {
                {"id", id},
                {"preset", preset},
                {"hotwords",
                 settings.value("hotwords", nlohmann::json::array())}};
            if (!asrService || signature != asrConfig) {
                if (asrService && asrService->streaming()) {
                    throw std::runtime_error("finish the active stream before "
                                             "changing the ASR model");
                }
                std::unique_ptr<zenny::core::SpeechRecognizer> next;
                if (auto online =
                        zenny::core::onlineAsrConfigFromJson(preset))
                {
                    next = std::make_unique<zenny::core::SpeechRecognizer>(
                        std::move(*online), asrHttpClient);
                }
                else {
                    auto models =
                        options.modelsDir.value_or(options.root / "models");
                    const auto directory =
                        preset.at("modelDirName").get<std::string>();
                    const auto fallbackModels =
                        options.fallbackModelsDir.value_or(
                            zenny::core::appDataDir() / "models");
                    if (!std::filesystem::is_directory(models / directory)) {
                        models = fallbackModels;
                    }
                    next = std::make_unique<zenny::core::SpeechRecognizer>(
                        zenny::core::asrConfigFromJson(config, models));
                }
                asrService = std::move(next);
                asrConfig = signature;
                asrLoaded = true;
            }
            return *asrService;
        };
        if (options.subtitleContext) {
            std::lock_guard lock(options.subtitleContext->mutex);
            options.subtitleContext->generate =
                [&](const std::filesystem::path &videoPath,
                    const zenny::core::ServiceSubtitleContext::CancelFn
                        &isCancelled,
                    const zenny::core::ServiceSubtitleContext::ProgressFn
                        &onProgress)
                -> std::expected<std::vector<zenny::core::SubtitleCue>,
                                 std::string> {
                try {
                    auto editor = zenny::core::createVideoEditor();
                    if (!editor) {
                        return std::unexpected("video editor unavailable");
                    }
                    auto audio = editor->extractAudio(videoPath, 16000, 1);
                    if (!audio) {
                        return std::unexpected(audio.error());
                    }
                    std::vector<float> samples(audio->samples.size());
                    for (std::size_t i = 0; i < audio->samples.size(); ++i) {
                        samples[i] =
                            static_cast<float>(audio->samples[i]) / 32768.0f;
                    }
                    const auto segments = zenny::core::segmentAudioBySilence(
                        samples, 16000, 8, 30, 250, 0.015f);
                    std::vector<zenny::core::SubtitleCue> cues;
                    const int total = static_cast<int>(segments.size());
                    int done = 0;
                    for (const auto &segment : segments) {
                        if (isCancelled && isCancelled()) {
                            return std::unexpected("cancelled");
                        }
                        const int start = std::max(0, segment.startSample);
                        const int count = std::min(
                            segment.sampleCount,
                            static_cast<int>(audio->samples.size()) - start);
                        if (count <= 0) {
                            ++done;
                            continue;
                        }
                        double sumSquares = 0.0;
                        for (int i = start; i < start + count; ++i) {
                            const double value =
                                samples[static_cast<std::size_t>(i)];
                            sumSquares += value * value;
                        }
                        const double rms = std::sqrt(sumSquares / count);
                        if (rms >= 0.004) {
                            std::string text;
                            {
                                std::lock_guard asrLock(asrMutex);
                                text = ensureAsr().transcribePcm(
                                    std::span<const std::int16_t>(
                                        audio->samples.data() + start, count),
                                    16000, true);
                            }
                            while (!text.empty() &&
                                   (text.back() == '\n' ||
                                    text.back() == '\r' || text.back() == ' '))
                            {
                                text.pop_back();
                            }
                            if (!text.empty()) {
                                cues.push_back(
                                    {static_cast<double>(start) * 1000.0 /
                                         16000.0,
                                     static_cast<double>(start + count) *
                                         1000.0 / 16000.0,
                                     std::move(text)});
                            }
                        }
                        ++done;
                        if (onProgress) {
                            onProgress(done, total);
                        }
                    }
                    if (cues.empty()) {
                        return std::unexpected("no speech recognized");
                    }
                    return cues;
                }
                catch (const std::exception &e) {
                    return std::unexpected(std::string(e.what()));
                }
            };
        }
        std::jthread asrWarmupThread;
        std::mutex speakerMutex;
        std::unique_ptr<zenny::core::SpeakerEmbedding> speaker;
        zenny::core::OcrModelCache ocrService;
        const auto resolveModelDir = [&](const std::string &name) {
            auto primary =
                options.modelsDir.value_or(options.root / "models") / name;
            if (std::filesystem::is_directory(primary)) {
                return primary;
            }
            return options.fallbackModelsDir.value_or(
                       zenny::core::appDataDir() / "models") /
                   name;
        };
        const auto ocrModelDir = resolveModelDir("ppocrv6_small");
        const auto recognizeImage = [&](std::span<const std::uint8_t> image) {
            if (options.recognizeImage) {
                auto result =
                    options.recognizeImage(image, options.cancellation);
                if (!result) {
                    throw HostServiceError(result.error());
                }
                return std::move(*result);
            }
            return ocrService.recognize(ocrModelDir, image);
        };
        const auto collectContext =
            [&](const nlohmann::json &settings,
                const std::function<void(std::string_view)> &onStage,
                std::string_view textToExclude)
            -> std::expected<std::string, std::string> {
            if (onStage) {
                onStage("Reading focused input context...");
            }
            try {
                const auto contextStart = std::chrono::steady_clock::now();
                const bool preferAccessibility =
                    settings.value("preferAccessibilityOverOcr", true);
                std::optional<std::string> accessibilityText;
                if (preferAccessibility) {
                    auto uiaText = zenny::core::readContextWindowText();
                    if (uiaText && !uiaText->empty()) {
                        accessibilityText = std::move(*uiaText);
                    }
                }
                std::string context;
                if (accessibilityText) {
                    // An accessibility-tree result is authoritative: OCR only
                    // runs when it yields nothing, even if filtering later
                    // leaves the context empty.
                    context = std::move(*accessibilityText);
                    const auto elapsedMs =
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - contextStart)
                            .count();
                    spdlog::info("[context] UIA extracted {} bytes ({} ms), "
                                 "OCR skipped",
                                 context.size(), elapsedMs);
                }
                else {
                    if (!preferAccessibility) {
                        spdlog::info("[context] Accessibility text disabled, "
                                     "using OCR");
                    }
                    const auto ocrStart = std::chrono::steady_clock::now();
                    auto image = zenny::core::captureContextWindow();
                    if (!image) {
                        throw std::runtime_error(image.error());
                    }
                    context = recognizeImage(*image).text;
                    const auto elapsedMs =
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - ocrStart)
                            .count();
                    spdlog::info(
                        "[context] OCR fallback extracted {} bytes ({} ms)",
                        context.size(), elapsedMs);
                }
                const bool englishOnly =
                    settings.value("ocrEnglishWordsOnly", false);
                const auto rawContextBytes = context.size();
                spdlog::info(
                    "[context] Filtering context ({} bytes, englishOnly={})",
                    rawContextBytes, englishOnly);
                const auto filterStart = std::chrono::steady_clock::now();
                auto filtered =
                    filterContextText(std::move(context), englishOnly);
                if (!filtered) {
                    throw std::runtime_error(filtered.error());
                }
                const auto filterMs =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - filterStart)
                        .count();
                spdlog::info("[context] Filtered context: {} -> {} bytes ({} ms)",
                             rawContextBytes, filtered->size(), filterMs);
                // Terms already spelled that way in the input cannot resolve a
                // correction; leaving them in only suggests the current text
                // is confirmed by the screen.
                auto terms =
                    zenny::core::excludeContextTerms(*filtered, textToExclude);
                spdlog::info("[context] Excluded input terms: {} -> {} bytes",
                             filtered->size(), terms.size());
                return terms;
            }
            catch (const std::exception &error) {
                return std::unexpected(error.what());
            }
        };
        // One history shared by the voice polish and the selection revision
        // flows; it lives for this process run only.
        zenny::core::PolishHistory polishHistory;
        const auto polishWithHistory =
            [&](HttpClient &http, const LlmConfig &config,
                const std::string &text, const std::string &context,
                const std::string &hotwords, const nlohmann::json &settings)
            -> std::expected<zenny::core::LlmOutput, std::string> {
            const auto rounds = settings.value("llmHistoryRounds", 20);
            polishHistory.setMaxRounds(
                static_cast<std::size_t>(std::clamp(rounds, 0, 100)));
            auto polished = zenny::core::polishText(
                http, config, text, context, hotwords, polishHistory.turns());
            if (polished) {
                polishHistory.record(text, polished->text);
            }
            return polished;
        };
        zenny::core::TtsModelCache ttsService;
        zenny::core::ModelInstaller modelInstaller;
        const auto configDocument = store.document();
        zenny::core::RecordingService recording(
            options.createAudioCapture
                ? options.createAudioCapture()
                : std::make_unique<zenny::core::MiniaudioCapture>());
        std::mutex recordingMutex;
        bool recordingReserved = false;
        const auto releaseRecording = [&] {
            if (recordingReserved) {
                recordingReserved = false;
                options.recordingReservation->release();
            }
        };
        bool recordingStreamActive = false;
        std::string lastPartialText;
        std::mutex streamQueueMutex;
        std::condition_variable streamQueueCv;
        std::vector<std::int16_t> streamPendingSamples;
        bool streamQueueStopping = false;
        std::thread streamWorker;
        const auto stopStreamWorker = [&] {
            {
                std::lock_guard queueLock(streamQueueMutex);
                streamQueueStopping = true;
            }
            streamQueueCv.notify_all();
            if (streamWorker.joinable()) {
                streamWorker.join();
            }
            std::lock_guard queueLock(streamQueueMutex);
            streamPendingSamples.clear();
            streamQueueStopping = false;
        };
        auto startRecording =
            [&](std::function<void(std::string_view)> onPartialText = {})
            -> std::expected<void, std::string> {
            stopStreamWorker();
            std::lock_guard lock(recordingMutex);
            if (recording.recording()) {
                return std::unexpected("already recording");
            }
            if (options.recordingReservation) {
                auto acquired =
                    options.recordingReservation->acquire(options.cancellation);
                if (!acquired) {
                    return std::unexpected(acquired.error());
                }
                recordingReserved = true;
            }
            zenny::core::RecordingOptions recOptions;
            recordingStreamActive = false;
            lastPartialText.clear();
            if (!options.transcribeAudio) {
                try {
                    std::lock_guard asrLock(asrMutex);
                    auto &asr = ensureAsr();
                    if (asr.supportsStreaming()) {
                        asr.startStream();
                        recordingStreamActive = true;
                        recOptions.retainSamples = false;
                        recOptions.onSamples =
                            [&](std::span<const std::int16_t> samples) {
                                std::lock_guard queueLock(streamQueueMutex);
                                streamPendingSamples.insert(
                                    streamPendingSamples.end(), samples.begin(),
                                    samples.end());
                                streamQueueCv.notify_one();
                            };
                        streamWorker = std::thread([&,
                                                    onPartialText = std::move(
                                                        onPartialText)] {
                            std::vector<std::int16_t> chunk;
                            while (true) {
                                {
                                    std::unique_lock queueLock(
                                        streamQueueMutex);
                                    streamQueueCv.wait(queueLock, [&] {
                                        return streamQueueStopping ||
                                               !streamPendingSamples.empty();
                                    });
                                    if (streamPendingSamples.empty() &&
                                        streamQueueStopping)
                                    {
                                        break;
                                    }
                                    chunk.swap(streamPendingSamples);
                                }
                                std::string partial;
                                {
                                    std::lock_guard asrLock(asrMutex);
                                    if (asrService && asrService->streaming()) {
                                        partial = asrService->acceptStream(
                                            chunk, 16000, 1);
                                    }
                                }
                                chunk.clear();
                                if (!partial.empty() &&
                                    partial != lastPartialText)
                                {
                                    lastPartialText = partial;
                                    if (onPartialText) {
                                        onPartialText(partial);
                                    }
                                }
                            }
                        });
                    }
                }
                catch (const std::exception &e) {
                    stopStreamWorker();
                    if (recordingStreamActive && asrService &&
                        asrService->streaming())
                    {
                        asrService->cancelStream();
                    }
                    recordingStreamActive = false;
                    releaseRecording();
                    return std::unexpected(e.what());
                }
            }
            auto started = recording.start(std::move(recOptions));
            if (!started) {
                stopStreamWorker();
                if (recordingStreamActive) {
                    std::lock_guard asrLock(asrMutex);
                    if (asrService && asrService->streaming()) {
                        asrService->cancelStream();
                    }
                    recordingStreamActive = false;
                }
                releaseRecording();
            }
            return started;
        };
        std::mutex resultMutex;
        std::string lastText;
        std::string lastError;
        const auto applyConfiguredRegex = [&](std::string &value,
                                              std::string &warningOut) {
            if (value.empty()) {
                return;
            }
            const auto rulesJson = store.state().value("regexReplacements",
                                                       nlohmann::json::array());
            if (!rulesJson.is_array() || rulesJson.empty()) {
                return;
            }
            std::vector<zenny::core::RegexReplacementRule> rules;
            for (const auto &item : rulesJson) {
                if (item.is_object() && item.contains("pattern") &&
                    item.contains("replacement") &&
                    item.at("pattern").is_string() &&
                    item.at("replacement").is_string())
                {
                    rules.push_back(
                        {item.at("pattern").get<std::string>(),
                         item.at("replacement").get<std::string>()});
                }
            }
            if (rules.empty()) {
                return;
            }
            auto replaced = zenny::core::applyRegexReplacements(value, rules);
            if (replaced) {
                value = std::move(*replaced);
            }
            else {
                if (!warningOut.empty()) {
                    warningOut += "; ";
                }
                warningOut += "regex: " + replaced.error();
            }
        };

        struct PendingKeywordStop
        {
            std::optional<std::string> mode;
            bool pressEnter = false;
            std::string matchedText;
            std::chrono::steady_clock::time_point deadline;
        };

        static constexpr auto kKeywordStopDebounce =
            std::chrono::milliseconds(800);
        std::mutex keywordStopMutex;
        std::optional<PendingKeywordStop> pendingKeywordStop;

        struct KeywordMatch
        {
            std::string strippedText;
            std::optional<std::string> mode;
            bool pressEnter = false;
        };

        const auto matchVoiceControlKeyword =
            [](std::string_view text,
               const nlohmann::json &settings) -> std::optional<KeywordMatch> {
            if (!settings.value("voiceControlKeywordsEnabled", true)) {
                return std::nullopt;
            }
            static constexpr std::array<std::string_view, 13> kPunct = {
                " ",  "　", "\t", "。", "，", "！", "？",
                "、", ".",  ",",  "!",  "?",  "；"};
            const auto trimTrailingPunct = [](std::string_view s) {
                while (!s.empty()) {
                    bool matched = false;
                    for (const auto p : kPunct) {
                        if (s.ends_with(p)) {
                            s.remove_suffix(p.size());
                            matched = true;
                            break;
                        }
                    }
                    if (!matched) {
                        break;
                    }
                }
                return s;
            };
            const auto matchSuffixIgnoringPunct =
                [&](std::string_view sv,
                    std::string_view kw) -> std::optional<std::string_view> {
                if (kw.empty()) {
                    return std::nullopt;
                }
                std::size_t ti = sv.size();
                std::size_t ki = kw.size();
                while (ki > 0) {
                    const bool atBoundary =
                        (ki == kw.size()) ||
                        ((static_cast<unsigned char>(kw[ki]) & 0xC0) != 0x80);
                    if (atBoundary) {
                        while (ti > 0) {
                            bool skipped = false;
                            for (const auto p : kPunct) {
                                if (ti >= p.size() &&
                                    sv.substr(0, ti).ends_with(p))
                                {
                                    ti -= p.size();
                                    skipped = true;
                                    break;
                                }
                            }
                            if (!skipped) {
                                break;
                            }
                        }
                    }
                    if (ti == 0 || sv[ti - 1] != kw[ki - 1]) {
                        return std::nullopt;
                    }
                    --ti;
                    --ki;
                }
                return trimTrailingPunct(sv.substr(0, ti));
            };

            struct KeywordRule
            {
                std::string keyword;
                std::optional<std::string> mode;
                bool isSend = false;
            };
            std::vector<KeywordRule> rules;
            auto addRule = [&](const char *key, const char *fallback,
                               std::optional<std::string> mode,
                               bool isSend = false) {
                const std::string raw =
                    settings.value(key, std::string(fallback));
                static constexpr std::array<std::string_view, 5> kSeparators = {
                    ",", "，", "、", ";", "；"};
                static constexpr std::array<std::string_view, 3> kSpaces = {
                    " ", "\t", "　"};
                const auto trimSpaces = [](std::string_view sv) {
                    while (!sv.empty()) {
                        bool stripped = false;
                        for (const auto sp : kSpaces) {
                            if (sv.starts_with(sp)) {
                                sv.remove_prefix(sp.size());
                                stripped = true;
                            }
                            if (sv.ends_with(sp)) {
                                sv.remove_suffix(sp.size());
                                stripped = true;
                            }
                        }
                        if (!stripped) {
                            break;
                        }
                    }
                    return sv;
                };
                std::size_t pos = 0;
                const std::string_view view(raw);
                while (pos <= view.size()) {
                    std::size_t next = view.size();
                    std::size_t sepLen = 0;
                    for (const auto sep : kSeparators) {
                        if (const auto found = view.find(sep, pos);
                            found != std::string_view::npos && found < next)
                        {
                            next = found;
                            sepLen = sep.size();
                        }
                    }
                    const auto token = trimSpaces(view.substr(pos, next - pos));
                    if (!token.empty()) {
                        rules.push_back({std::string(token), mode, isSend});
                    }
                    if (sepLen == 0) {
                        break;
                    }
                    pos = next + sepLen;
                }
            };
            addRule("voiceStopOcrLlmKeyword", "结束录音并修复", "asr_llm_ocr");
            addRule("voiceStopLlmKeyword", "结束录音并整理", "asr_llm");
            addRule("voiceStopAsrKeyword", "结束录音", "asr_only");
            addRule("voiceSendKeyword", "发送出去", std::nullopt, true);
            std::sort(rules.begin(), rules.end(),
                      [](const auto &a, const auto &b) {
                          return a.keyword.size() > b.keyword.size();
                      });

            auto trimmed = trimTrailingPunct(text);
            std::optional<std::string> matchedMode;
            bool matchedSend = false;
            for (int pass = 0; pass < 2; ++pass) {
                bool matchedThisPass = false;
                for (const auto &rule : rules) {
                    if (rule.isSend ? matchedSend : matchedMode.has_value()) {
                        continue;
                    }
                    if (const auto prefix =
                            matchSuffixIgnoringPunct(trimmed, rule.keyword))
                    {
                        trimmed = *prefix;
                        if (rule.isSend) {
                            matchedSend = true;
                        }
                        else {
                            matchedMode = rule.mode;
                        }
                        matchedThisPass = true;
                        break;
                    }
                }
                if (!matchedThisPass) {
                    break;
                }
            }
            if (!matchedMode && !matchedSend) {
                return std::nullopt;
            }
            return KeywordMatch{std::string(trimmed), std::move(matchedMode),
                                matchedSend};
        };

        auto finishRecording = [&](const std::function<void(std::string_view)>
                                       &onStage = {},
                                   std::optional<std::string> modeOverride =
                                       std::nullopt,
                                   bool *pressEnterOut = nullptr) {
            std::lock_guard lock(recordingMutex);
            const bool wasStreaming = recordingStreamActive;
            recordingStreamActive = false;
            auto samples = recording.stop();
            stopStreamWorker();
            releaseRecording();
            if (!samples) {
                if (wasStreaming) {
                    std::lock_guard asrLock(asrMutex);
                    if (asrService && asrService->streaming()) {
                        asrService->cancelStream();
                    }
                }
                return samples.error();
            }
            try {
                const auto document = store.document();
                const auto &settings = document.at("settings");
                const auto initialMode =
                    modeOverride
                        ? *modeOverride
                        : settings.value("activeMode", std::string("asr_only"));
                const bool addPunctuation =
                    initialMode != "asr_llm" && initialMode != "asr_llm_ocr";
                std::string text;
                if (wasStreaming) {
                    std::lock_guard asrLock(asrMutex);
                    if (asrService && asrService->streaming()) {
                        text = asrService->finishStream(addPunctuation);
                    }
                }
                else if (options.transcribeAudio) {
                    const auto pcm = zenny::core::pcm16LittleEndian(*samples);
                    const auto wav = zenny::core::encodePcm16Wav(pcm, 16000, 1);
                    if (!wav) {
                        throw std::runtime_error(wav.error());
                    }
                    auto result =
                        options.transcribeAudio(*wav, options.cancellation);
                    if (!result) {
                        throw std::runtime_error(result.error());
                    }
                    text = std::move(result->text);
                }
                else {
                    std::lock_guard lock(asrMutex);
                    text = ensureAsr().transcribePcm(*samples, 16000,
                                                     addPunctuation);
                }
                std::string warning;
                applyConfiguredRegex(text, warning);
                if (auto kwMatch = matchVoiceControlKeyword(text, settings)) {
                    spdlog::info("[voice] Control keyword matched -> mode={}, "
                                 "pressEnter={}",
                                 kwMatch->mode ? *kwMatch->mode : "(default)",
                                 kwMatch->pressEnter);
                    text = std::move(kwMatch->strippedText);
                    if (!modeOverride && kwMatch->mode) {
                        modeOverride = kwMatch->mode;
                    }
                    if (pressEnterOut && kwMatch->pressEnter) {
                        *pressEnterOut = true;
                    }
                }
                const auto hasEffectiveSpeechText = [](std::string_view sv) {
                    for (std::size_t i = 0; i < sv.size();) {
                        utf8proc_int32_t cp = 0;
                        const auto n = utf8proc_iterate(
                            reinterpret_cast<const utf8proc_uint8_t *>(
                                sv.data() + i),
                            static_cast<utf8proc_ssize_t>(sv.size() - i), &cp);
                        if (n <= 0) {
                            break;
                        }
                        const auto cat = utf8proc_category(cp);
                        const bool isIgnorable =
                            (cat >= UTF8PROC_CATEGORY_ZS &&
                             cat <= UTF8PROC_CATEGORY_ZP) ||
                            (cat >= UTF8PROC_CATEGORY_CC &&
                             cat <= UTF8PROC_CATEGORY_CO) ||
                            (cat >= UTF8PROC_CATEGORY_PC &&
                             cat <= UTF8PROC_CATEGORY_PO);
                        if (!isIgnorable) {
                            return true;
                        }
                        i += static_cast<std::size_t>(n);
                    }
                    return false;
                };
                if (!hasEffectiveSpeechText(text)) {
                    std::lock_guard resultLock(resultMutex);
                    lastText.clear();
                    lastError = std::move(warning);
                    return std::string{};
                }
                const auto mode =
                    modeOverride
                        ? *modeOverride
                        : settings.value("activeMode", std::string("asr_only"));
                if (!text.empty() &&
                    (mode == "asr_llm" || mode == "asr_llm_ocr"))
                {
                    std::string context;
                    if (mode == "asr_llm_ocr") {
                        auto collected =
                            collectContext(settings, onStage, text);
                        if (collected) {
                            context = std::move(*collected);
                        }
                        else {
                            warning = std::string("OCR context: ") +
                                      collected.error();
                        }
                    }
                    if (onStage) {
                        onStage("Polishing recognition result...");
                    }
                    try {
                        const auto &provider =
                            document.at("llmPresets")
                                .at(settings.at("llmProviderId")
                                        .get<std::string>());
                        zenny::core::LlmConfig config{
                            provider.value("endpoint", std::string{}),
                            provider.value("currentModel", std::string{}),
                            provider.value("apiKey", std::string{}),
                            settings.value("llmSystemPrompt", std::string{}),
                            settings.value("llmUserPrompt", std::string{}),
                            provider.value("managedLocalService", false)};
                        std::string hotwords;
                        for (const auto &word : settings.value(
                                 "hotwords", nlohmann::json::array()))
                        {
                            if (word.is_string()) {
                                if (!hotwords.empty()) {
                                    hotwords += ' ';
                                }
                                hotwords += word.get<std::string>();
                            }
                        }
                        zenny::core::CprHttpClient http;
                        auto polished = polishWithHistory(
                            http, config, text, context, hotwords, settings);
                        if (!polished) {
                            throw std::runtime_error(polished.error());
                        }
                        if (!polished->text.empty()) {
                            text = std::move(polished->text);
                            applyConfiguredRegex(text, warning);
                        }
                    }
                    catch (const std::exception &error) {
                        if (!warning.empty()) {
                            warning += "; ";
                        }
                        warning += std::string("LLM: ") + error.what();
                    }
                }
                saveHistory(text);
                std::lock_guard resultLock(resultMutex);
                lastText = std::move(text);
                lastError = std::move(warning);
                return std::string{};
            }
            catch (const std::exception &e) {
                std::lock_guard resultLock(resultMutex);
                lastError = e.what();
                return lastError;
            }
        };
        if (options.chatVoiceContext) {
            std::lock_guard lock(options.chatVoiceContext->mutex);
            options.chatVoiceContext->start =
                [&]() -> std::expected<void, std::string> {
                return startRecording();
            };
            options.chatVoiceContext->stop =
                [&]() -> std::expected<std::string, std::string> {
                if (!recording.recording()) {
                    return std::unexpected("not recording");
                }
                const std::string error = finishRecording();
                if (!error.empty()) {
                    return std::unexpected(error);
                }
                std::lock_guard resultLock(resultMutex);
                return lastText;
            };
        }
        auto hotkey = zenny::core::createDesktopHotkey();
        std::mutex streamedTextMutex;
        std::string streamedText;

        auto revisionHotkey = zenny::core::createDesktopHotkey();
        auto screenshotHotkey = zenny::core::createDesktopHotkey();
        auto voiceOverlay = options.noHotkey
                                ? nullptr
                                : (options.createVoiceOverlay
                                       ? options.createVoiceOverlay()
                                       : zenny::core::createVoiceOverlay());
        const auto modeIcon = [](std::string_view mode) -> std::string {
            if (mode == "asr_only") {
                return "🎙";
            }
            if (mode == "asr_llm") {
                return "🎙✨";
            }
            return "🎙✨📄";
        };
        const auto isZhOverlay = [&]() -> bool {
            std::string lang;
            if (options.resolveLanguage) {
                lang = options.resolveLanguage();
            }
            if (lang.empty()) {
                lang = store.state().value("language", std::string("system"));
            }
            if (lang == "zh" || lang == "zh-CN" || lang.starts_with("zh")) {
                return true;
            }
            if (lang == "en" || lang.starts_with("en")) {
                return false;
            }
            try {
                const std::string sys = std::locale("").name();
                return sys.find("Chinese") != std::string::npos ||
                       sys.find("zh") != std::string::npos;
            }
            catch (...) {
                return false;
            }
        };
        const auto overlayText = [&](std::string_view enText) -> std::string {
            if (!isZhOverlay()) {
                return std::string(enText);
            }
            if (enText == "Recording...") {
                return "正在录音...";
            }
            if (enText == "Loading model...") {
                return "正在加载模型...";
            }
            if (enText == "Recognizing...") {
                return "正在识别...";
            }
            if (enText == "Reading focused input context...") {
                return "正在读取屏幕上下文...";
            }
            if (enText == "Polishing recognition result...") {
                return "正在 AI 润色...";
            }
            if (enText == "Correcting selected text with AI...") {
                return "正在 AI 修订选中文本...";
            }
            if (enText == "Selected text revised") {
                return "选中文本已修订";
            }
            if (enText == "Screenshot failed") {
                return "截图失败";
            }
            if (enText == "AI query is not available") {
                return "AI 提问不可用";
            }
            return std::string(enText);
        };
        const auto showOverlay = [&](std::string title, std::string detail,
                                     bool busy) {
            if (!voiceOverlay) {
                return;
            }
            const double opacity = store.state().value("overlayOpacity", 0.85);
            voiceOverlay->show(
                {std::move(title), std::move(detail), busy, opacity});
        };
        const auto hideOverlayAfter = [&](int milliseconds) {
            if (voiceOverlay) {
                voiceOverlay->hideAfter(milliseconds);
            }
        };
        std::string hotkeyError;
        std::string revisionHotkeyError;
        std::string screenshotHotkeyError;
        std::optional<std::string> activeShortcut;
        std::optional<std::string> activeRevisionShortcut;
        std::optional<std::string> activeScreenshotShortcut;
        std::atomic_bool screenshotActive{false};
        std::atomic_bool revisionActive{false};
        auto screenshotOverlay =
            options.noHotkey || !options.createScreenshotOverlay
                ? nullptr
                : options.createScreenshotOverlay();
        auto recordingOverlay =
            options.noHotkey || !options.createRecordingOverlay
                ? nullptr
                : options.createRecordingOverlay();

        struct PrepareData
        {
            int x = 0;
            int y = 0;
            int width = 0;
            int height = 0;
            zenny::core::RecordingFormat format =
                zenny::core::RecordingFormat::Mp4;
            zenny::core::ScreenRecordingOptions options;
        };

        std::shared_ptr<zenny::core::ScreenRecorder> screenRecorder;
        std::mutex screenRecordingMutex;
        std::atomic_bool recordingActive{false};
        std::atomic_bool recordingPreparing{false};
        std::atomic_bool recordingPaused{false};
        const auto stopScreenRecording = [&] {
            std::shared_ptr<zenny::core::ScreenRecorder> recorder;
            {
                std::lock_guard lock(screenRecordingMutex);
                recorder = screenRecorder;
            }
            if (recorder) {
                recorder->stop();
            }
        };
        const auto cancelRecordingPreparation = [&] {
            if (!recordingPreparing.exchange(false)) {
                return;
            }
            if (recordingOverlay) {
                recordingOverlay->hide();
            }
        };

        const auto loadScreenRecordingOptions = [&]() {
            zenny::core::ScreenRecordingOptions opts;
            const auto settings =
                store.document().value("settings", nlohmann::json::object());
            opts.quality = zenny::core::recordingQualityFromKey(
                settings.value("recordingQuality", std::string("medium")));
            opts.codec = zenny::core::recordingCodecFromKey(
                settings.value("recordingCodec", std::string("h264")));
            opts.audioSource = zenny::core::recordingAudioSourceFromKey(
                settings.value("recordingAudioSource", std::string("none")));
            opts.mouseHighlight =
                settings.value("recordingMouseHighlight", false);
            opts.keyboardDisplay =
                settings.value("recordingKeyboardDisplay", false);
            return opts;
        };

        const auto startRecorderNow =
            [&](int sx, int sy, int sw, int sh,
                zenny::core::RecordingFormat fmt,
                zenny::core::ScreenRecordingOptions opts) -> bool {
            auto path = zenny::core::defaultRecordingPath(fmt);
            if (!path) {
                showOverlay("⚠", path.error(), false);
                hideOverlayAfter(2500);
                return false;
            }
            if (fmt == zenny::core::RecordingFormat::Gif) {
                opts.audioSource = zenny::core::RecordingAudioSource::None;
            }
            const auto preset = zenny::core::recordingPresetFor(opts.quality);
            spdlog::info(
                "[recording] Starting {}x{} at {},{} ({}) quality={} "
                "fps={} bitrate={}kbps codec={} audio={} mouse={} keys={}",
                sw, sh, sx, sy,
                fmt == zenny::core::RecordingFormat::Gif ? "GIF" : "MP4",
                zenny::core::recordingQualityKey(opts.quality), preset.fps,
                preset.bitrateKbps, zenny::core::recordingCodecKey(opts.codec),
                zenny::core::recordingAudioSourceKey(opts.audioSource),
                opts.mouseHighlight ? "on" : "off",
                opts.keyboardDisplay ? "on" : "off");
            auto recorder = std::make_shared<zenny::core::ScreenRecorder>();
            zenny::core::ScreenRecordingSpec spec;
            spec.format = fmt;
            spec.outputPath = *path;
            spec.x = sx;
            spec.y = sy;
            spec.width = std::max(2, sw & ~1);
            spec.height = std::max(2, sh & ~1);
            spec.fps = preset.fps;
            spec.maxLongEdge = preset.maxLongEdge;
            spec.bitrateKbps = preset.bitrateKbps;
            spec.codec = opts.codec;
            spec.audioSource = opts.audioSource;
            spec.mouseHighlight = opts.mouseHighlight;
            spec.keyboardDisplay = opts.keyboardDisplay;
            {
                std::lock_guard lock(screenRecordingMutex);
                screenRecorder = recorder;
            }
            recordingActive.store(true);
            recordingPaused.store(false);
            const bool chinese = isZhOverlay();
            const auto started = recorder->start(
                spec,
                [&, path = *path, chinese](
                    std::expected<std::filesystem::path, std::string> result) {
                    recordingActive.store(false);
                    recordingPreparing.store(false);
                    recordingPaused.store(false);
                    if (recordingOverlay) {
                        recordingOverlay->hide();
                    }
                    if (result) {
                        if (options.onRecordingFinished) {
                            try {
                                options.onRecordingFinished(*result);
                            }
                            catch (const std::exception &callbackError) {
                                spdlog::error(
                                    "[recording] finished callback failed: {}",
                                    callbackError.what());
                            }
                        }
                        const auto utf8 = result->u8string();
                        const std::string text(
                            reinterpret_cast<const char *>(utf8.data()),
                            utf8.size());
                        showOverlay(
                            "🎬",
                            (chinese ? "录屏已保存：" : "Recording saved: ") +
                                text,
                            false);
                    }
                    else {
                        showOverlay(
                            "⚠",
                            (chinese ? "录屏失败：" : "Recording failed: ") +
                                result.error(),
                            false);
                    }
                    hideOverlayAfter(3000);
                });
            if (!started) {
                recordingActive.store(false);
                {
                    std::lock_guard lock(screenRecordingMutex);
                    if (screenRecorder == recorder) {
                        screenRecorder.reset();
                    }
                }
                showOverlay("⚠", started.error(), false);
                hideOverlayAfter(2500);
                return false;
            }
            return true;
        };

        const auto startScreenRecording =
            [&](int x, int y, int width, int height,
                zenny::core::RecordingFormat format) {
                if (recordingActive.load() || recordingPreparing.load()) {
                    return;
                }
                const auto options = loadScreenRecordingOptions();
                if (!recordingOverlay) {
                    recordingPreparing.store(true);
                    if (startRecorderNow(x, y, width, height, format,
                                         options)) {
                        recordingPreparing.store(false);
                    }
                    return;
                }
                auto prepare = std::make_shared<PrepareData>();
                prepare->x = x;
                prepare->y = y;
                prepare->width = width;
                prepare->height = height;
                prepare->format = format;
                prepare->options = options;
                recordingPreparing.store(true);
                const bool chinese = isZhOverlay();

                zenny::core::RecordingOverlayCallbacks callbacks;
                callbacks.onStart = [&, prepare]() {
                    if (startRecorderNow(prepare->x, prepare->y, prepare->width,
                                         prepare->height, prepare->format,
                                         prepare->options))
                    {
                        recordingPreparing.store(false);
                        if (recordingOverlay) {
                            recordingOverlay->setState(
                                zenny::core::RecordingOverlayState::Recording);
                        }
                    }
                    else if (recordingOverlay) {
                        recordingOverlay->setState(
                            zenny::core::RecordingOverlayState::Preparing);
                    }
                };
                callbacks.onPause = [&]() {
                    std::shared_ptr<zenny::core::ScreenRecorder> recorder;
                    {
                        std::lock_guard lock(screenRecordingMutex);
                        recorder = screenRecorder;
                    }
                    if (recorder) {
                        recorder->pause();
                        recordingPaused.store(true);
                        spdlog::info("[recording] Paused");
                    }
                };
                callbacks.onResume = [&]() {
                    std::shared_ptr<zenny::core::ScreenRecorder> recorder;
                    {
                        std::lock_guard lock(screenRecordingMutex);
                        recorder = screenRecorder;
                    }
                    if (recorder) {
                        recorder->resume();
                        recordingPaused.store(false);
                        spdlog::info("[recording] Resumed");
                    }
                };
                callbacks.onStop = [&]() {
                    if (recordingOverlay) {
                        recordingOverlay->setState(
                            zenny::core::RecordingOverlayState::Finishing);
                    }
                    spdlog::info("[recording] Stopping recording");
                    stopScreenRecording();
                };
                callbacks.onCancel = [&]() {
                    recordingPreparing.store(false);
                    spdlog::info("[recording] Preparation cancelled");
                };
                callbacks.onOptionsChanged =
                    [&,
                     prepare](const zenny::core::ScreenRecordingOptions &opts) {
                        prepare->options = opts;
                        nlohmann::json patch = {
                            {"recordingQuality",
                             zenny::core::recordingQualityKey(opts.quality)},
                            {"recordingCodec",
                             zenny::core::recordingCodecKey(opts.codec)},
                            {"recordingAudioSource",
                             zenny::core::recordingAudioSourceKey(
                                 opts.audioSource)},
                            {"recordingMouseHighlight", opts.mouseHighlight},
                            {"recordingKeyboardDisplay", opts.keyboardDisplay},
                        };
                        std::string patchError;
                        if (!store.applyPatch(patch, patchError)) {
                            spdlog::error(
                                "[recording] Failed to save options: {}",
                                patchError);
                            return;
                        }
                        notifyConfigChanged();
                    };
                recordingOverlay->show(x, y, std::max(2, width & ~1),
                                       std::max(2, height & ~1), chinese,
                                       format, options, std::move(callbacks));
            };
        const auto reviseSelection = [&](std::string_view text)
            -> std::expected<std::string, std::string> {
            try {
                const auto document = store.document();
                const auto &settings = document.at("settings");
                const auto &provider =
                    document.at("llmPresets")
                        .at(settings.at("llmProviderId").get<std::string>());
                if (provider.value("endpoint", std::string{}).empty()) {
                    return std::unexpected("no LLM provider is configured");
                }
                const zenny::core::LlmConfig config{
                    provider.value("endpoint", std::string{}),
                    provider.value("currentModel", std::string{}),
                    provider.value("apiKey", std::string{}),
                    settings.value("llmSystemPrompt", std::string{}),
                    settings.value("llmUserPrompt", std::string{}),
                    provider.value("managedLocalService", false)};
                std::string hotwords;
                for (const auto &word :
                     settings.value("hotwords", nlohmann::json::array()))
                {
                    if (word.is_string()) {
                        if (!hotwords.empty()) {
                            hotwords += '\n';
                        }
                        hotwords += word.get<std::string>();
                    }
                }
                std::string context;
                if (auto collected = collectContext(
                        settings,
                        [&](std::string_view stage) {
                            showOverlay("✨", overlayText(stage), true);
                        },
                        text);
                    collected)
                {
                    context = std::move(*collected);
                }
                else {
                    spdlog::warn("[revision] Context unavailable: {}",
                                 collected.error());
                }
                spdlog::info("[revision] Updating overlay before LLM request");
                showOverlay("✨",
                            overlayText("Correcting selected text with AI..."),
                            true);
                zenny::core::CprHttpClient http;
                spdlog::info("[revision] Calling polishText (endpoint={}, model={})",
                             config.endpoint, config.model);
                const auto polishStart = std::chrono::steady_clock::now();
                auto polished =
                    polishWithHistory(http, config, std::string(text), context,
                                      hotwords, settings);
                spdlog::info(
                    "[revision] LLM polish finished in {} ms",
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - polishStart)
                        .count());
                if (!polished) {
                    return std::unexpected(polished.error());
                }
                return std::move(polished->text);
            }
            catch (const std::exception &error) {
                return std::unexpected(error.what());
            }
        };
        // GNOME keeps its own copy of global shortcut bindings in the same
        // store that GNOME Settings reads. A hotkey saved in ZenVox is pushed
        // there once, when it changes: no background polling of the desktop
        // state, the app side is simply mirrored into the desktop.
        const std::array<std::pair<const char *, const char *>, 3>
            desktopBindingKeys{{
                {"zenny_voice_toggle", "triggerHotkey"},
                {"zenny_revision", "revisionHotkey"},
                {"zenny_screenshot", "screenshotHotkey"},
            }};
        std::map<std::string, std::string> desktopSyncedBindings;
        {
            const auto state = store.state();
            for (const auto &[id, configKey] : desktopBindingKeys) {
                const auto value = state.value(configKey, std::string{});
                if (!value.empty()) {
                    desktopSyncedBindings.emplace(id, value);
                }
            }
        }
        const auto syncDesktopBinding = [&](const std::string &id,
                                            const std::string &shortcut) {
            if (options.noHotkey || !hotkey || !hotkey->syncsDesktopBindings())
            {
                return;
            }
            const auto synced = desktopSyncedBindings.find(id);
            if (synced != desktopSyncedBindings.end() &&
                synced->second == shortcut)
            {
                return;
            }
            desktopSyncedBindings[id] = shortcut;
            if (hotkey->setDesktopBinding(id, shortcut)) {
                spdlog::info("[hotkey] Synced {} = {} to desktop", id,
                             shortcut);
            }
        };
        auto refreshRevisionHotkey = [&] {
            if (options.noHotkey) {
                return;
            }
            const auto shortcut =
                store.state().value("revisionHotkey", std::string{});
            if (activeRevisionShortcut && *activeRevisionShortcut == shortcut) {
                return;
            }
            activeRevisionShortcut = shortcut;
            std::string error;
            if (!revisionHotkey) {
                if (!shortcut.empty()) {
                    error = "global hotkeys are not supported on this platform";
                }
            }
            else if (!shortcut.empty() && shortcut == store.triggerHotkey()) {
                revisionHotkey->stop();
                syncDesktopBinding("zenny_revision", {});
                error = "selection revision hotkey conflicts with the voice "
                        "trigger";
            }
            else if (shortcut.empty()) {
                revisionHotkey->stop();
                syncDesktopBinding("zenny_revision", {});
            }
            else {
                auto registered = revisionHotkey->start(
                    shortcut,
                    [&] {
                        if (revisionActive.exchange(true)) {
                            spdlog::warn(
                                "[revision] A revision is still running; "
                                "ignoring shortcut");
                            return;
                        }
                        struct ActiveGuard
                        {
                            std::atomic_bool &flag;
                            ~ActiveGuard()
                            {
                                flag.store(false);
                            }
                        } activeGuard{revisionActive};
                        spdlog::info("[revision] Revising selected text...");
                        showOverlay(
                            "✨",
                            overlayText("Correcting selected text with AI..."),
                            true);
                        const auto settings = store.state();
                        const zenny::core::TextOutputOptions outputOptions{
                            settings.value("useClipboard", false),
                            settings.value("copyToClipboard", false),
                            settings.value("restoreClipboard", true)};
                        std::string selectedText;
                        std::string revisedText;
                        auto revised = zenny::core::reviseActiveSelection(
                            [&](std::string_view text)
                                -> std::expected<std::string, std::string> {
                                selectedText.assign(text);
                                auto result = reviseSelection(text);
                                if (result) {
                                    revisedText = *result;
                                }
                                return result;
                            },
                            outputOptions);
                        if (!revised) {
                            spdlog::error("[revision] Revision failed: {}",
                                          revised.error());
                            showOverlay("⚠", revised.error(), false);
                            hideOverlayAfter(2500);
                            std::lock_guard lock(resultMutex);
                            lastError = "revision: " + revised.error();
                        }
                        else {
                            spdlog::info("[revision] Selected text revised");
                            if (!revisedText.empty() &&
                                revisedText != selectedText)
                            {
                                saveHistory(revisedText);
                            }
                            showOverlay("✨",
                                        overlayText("Selected text revised"),
                                        false);
                            hideOverlayAfter(1500);
                        }
                    },
                    "zenny_revision", "Revise selected text");
                if (!registered) {
                    error = registered.error();
                }
                else {
                    syncDesktopBinding("zenny_revision", shortcut);
                }
            }
            if (!error.empty()) {
                spdlog::error("revision hotkey: {}", error);
            }
            std::lock_guard lock(resultMutex);
            revisionHotkeyError = std::move(error);
        };
        auto refreshScreenshotHotkey = [&] {
            if (options.noHotkey) {
                return;
            }
            const auto shortcut =
                store.state().value("screenshotHotkey", std::string{});
            if (activeScreenshotShortcut &&
                *activeScreenshotShortcut == shortcut)
            {
                return;
            }
            activeScreenshotShortcut = shortcut;
            std::string error;
            if (!screenshotHotkey || !screenshotOverlay) {
                if (!shortcut.empty()) {
                    error = "screenshot is not supported on this platform";
                }
            }
            else if (!shortcut.empty() &&
                     (shortcut == store.triggerHotkey() ||
                      shortcut ==
                          store.state().value("revisionHotkey", std::string{})))
            {
                screenshotHotkey->stop();
                syncDesktopBinding("zenny_screenshot", {});
                error = "screenshot hotkey conflicts with another hotkey";
            }
            else if (shortcut.empty()) {
                screenshotHotkey->stop();
                syncDesktopBinding("zenny_screenshot", {});
            }
            else {
                auto registered = screenshotHotkey->start(
                    shortcut,
                    [&] {
                        if (recordingActive.load()) {
                            spdlog::info("[recording] Stopping recording");
                            if (recordingOverlay) {
                                recordingOverlay->setState(
                                    zenny::core::RecordingOverlayState::
                                        Finishing);
                            }
                            stopScreenRecording();
                            return;
                        }
                        if (recordingPreparing.load()) {
                            cancelRecordingPreparation();
                            return;
                        }
                        if (screenshotActive.exchange(true)) {
                            return;
                        }
                        spdlog::info("[screenshot] Capturing virtual screen");
                        auto desktop = zenny::core::captureVirtualScreen();
                        if (!desktop) {
                            screenshotActive.store(false);
                            spdlog::error("[screenshot] Capture failed: {}",
                                          desktop.error());
                            showOverlay("⚠",
                                        overlayText("Screenshot failed") +
                                            ": " + desktop.error(),
                                        false);
                            hideOverlayAfter(2500);
                            return;
                        }
                        zenny::core::ScreenshotRequest request;
                        request.desktop = std::move(*desktop);
                        request.chinese = isZhOverlay();
                        const auto screenshotSettings = store.document().value(
                            "settings", nlohmann::json::object());
                        const auto screenshotFormat = screenshotSettings.value(
                            "screenshotFormat", std::string("webp"));
                        if (screenshotFormat == "png") {
                            request.saveFormat =
                                zenny::core::ScreenshotFormat::Png;
                        }
                        else if (screenshotFormat == "jpeg") {
                            request.saveFormat =
                                zenny::core::ScreenshotFormat::Jpeg;
                        }
                        else {
                            request.saveFormat =
                                zenny::core::ScreenshotFormat::WebP;
                        }
                        request.recognizePng =
                            [&](const std::vector<std::uint8_t> &png)
                            -> zenny::core::ScreenshotOcrResult {
                            const auto recognized = recognizeImage(png);
                            zenny::core::ScreenshotOcrResult result;
                            result.text = recognized.text;
                            result.regions.reserve(recognized.regions.size());
                            for (const auto &region : recognized.regions) {
                                result.regions.push_back(
                                    {region.text, region.x, region.y,
                                     region.width, region.height});
                            }
                            return result;
                        };
                        request.askAi = [&](std::string base64Png) {
                            if (options.onScreenshotAskAi) {
                                options.onScreenshotAskAi(std::move(base64Png));
                            }
                            else {
                                showOverlay(
                                    "⚠",
                                    overlayText("AI query is not available"),
                                    false);
                                hideOverlayAfter(2500);
                            }
                        };
                        request.notify = [&](std::string detail, bool error) {
                            showOverlay(error ? "⚠" : "📷", std::move(detail),
                                        false);
                            hideOverlayAfter(2500);
                        };
                        request.startRecording =
                            [&](int x, int y, int width, int height,
                                zenny::core::RecordingFormat format) {
                                startScreenRecording(x, y, width, height,
                                                     format);
                            };
                        request.onFinished = [&] {
                            screenshotActive.store(false);
                        };
                        screenshotOverlay->show(std::move(request));
                    },
                    "zenny_screenshot", "Take a screenshot");
                if (!registered) {
                    error = registered.error();
                }
                else {
                    syncDesktopBinding("zenny_screenshot", shortcut);
                }
            }
            if (!error.empty()) {
                spdlog::error("screenshot hotkey: {}", error);
            }
            std::lock_guard lock(resultMutex);
            screenshotHotkeyError = std::move(error);
        };
        const auto completeRecordingAndOutput = [&](std::optional<std::string>
                                                        modeOverride,
                                                    bool pressEnter = false) {
            {
                std::lock_guard lock(keywordStopMutex);
                pendingKeywordStop.reset();
            }
            const auto mode =
                modeOverride ? *modeOverride
                             : store.state().value("activeMode",
                                                   std::string("asr_only"));
            const auto icon = modeIcon(mode);
            spdlog::info("[voice] Recording stopped ({}), recognizing...",
                         mode);
            showOverlay(icon, overlayText("Recognizing..."), true);
            // Capture the tail of the final syllable before closing mic.
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            const auto error = finishRecording(
                [&](std::string_view stage) {
                    spdlog::info("[voice] {}", stage);
                    showOverlay(icon, overlayText(stage), true);
                },
                modeOverride, &pressEnter);
            std::string previousStreamed;
            {
                std::lock_guard streamLock(streamedTextMutex);
                previousStreamed = std::exchange(streamedText, {});
            }
            if (!error.empty()) {
                if (!options.insertText && !previousStreamed.empty()) {
                    (void)zenny::core::replaceStreamedTextInActiveWindow(
                        previousStreamed, "", {});
                }
                spdlog::error("[voice] Recognition failed: {}", error);
                showOverlay("⚠", error, false);
                hideOverlayAfter(2500);
                return;
            }
            std::string text;
            std::string warning;
            {
                std::lock_guard lock(resultMutex);
                text = lastText;
                warning = lastError;
            }
            if (!warning.empty()) {
                spdlog::warn("[voice] Warning: {}", warning);
            }
            if (text.empty()) {
                if (!options.insertText && !previousStreamed.empty()) {
                    (void)zenny::core::replaceStreamedTextInActiveWindow(
                        previousStreamed, "", {});
                }
                spdlog::info("[voice] No speech recognized");
                if (voiceOverlay) {
                    voiceOverlay->hide();
                }
                return;
            }
            spdlog::info("[voice] Recognized: {}", text);
            if (!previousStreamed.empty()) {
                spdlog::info("[voice] Replacing streamed text (prev=\"{}\", "
                             "final=\"{}\")",
                             previousStreamed, text);
            }
            const auto delay = store.state().value("pasteDelayMs", 0);
            if (delay > 0) {
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(std::min(delay, 5000)));
            }
            const auto settings = store.state();
            const zenny::core::TextOutputOptions outputOptions{
                settings.value("useClipboard", false),
                settings.value("copyToClipboard", false),
                settings.value("restoreClipboard", true)};
            if (outputOptions.copyToClipboard && options.copyTextToClipboard) {
                try {
                    options.copyTextToClipboard(text);
                }
                catch (const std::exception &error) {
                    spdlog::error("[voice] Clipboard copy failed: {}",
                                  error.what());
                }
            }
            auto inserted =
                options.insertText
                    ? options.insertText(text)
                    : (!previousStreamed.empty()
                           ? zenny::core::replaceStreamedTextInActiveWindow(
                                 previousStreamed, text, outputOptions)
                           : zenny::core::outputTextToActiveWindow(
                                 text, outputOptions));
            if (!inserted) {
                spdlog::error("[voice] Text input failed: {}",
                              inserted.error());
                showOverlay("⚠", inserted.error(), false);
                hideOverlayAfter(2500);
                std::lock_guard lock(resultMutex);
                if (!lastError.empty()) {
                    lastError += "; ";
                }
                lastError += "text input: " + inserted.error();
            }
            else {
                spdlog::info("[voice] Inserted text into active window");
                if (pressEnter && !options.insertText) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                    if (auto enterResult =
                            zenny::core::sendEnterKeyToActiveWindow();
                        !enterResult)
                    {
                        spdlog::error("[voice] Enter key failed: {}",
                                      enterResult.error());
                    }
                    else {
                        spdlog::info("[voice] Sent Enter key");
                    }
                }
                if (voiceOverlay) {
                    voiceOverlay->hide();
                }
            }
        };
        zenny::core::WakeWordService wakeWordService;
        std::atomic_bool pendingWakeStart{false};
        auto nextWakeRetry = std::chrono::steady_clock::time_point::min();

        const auto beginVoiceRecording = [&] {
            wakeWordService.stop();
            pendingWakeStart = false;
            const auto mode =
                store.state().value("activeMode", std::string("asr_only"));
            const auto icon = modeIcon(mode);
            showOverlay(
                icon,
                overlayText((!options.transcribeAudio && !asrLoaded.load())
                                ? "Loading model..."
                                : "Recording..."),
                true);
            {
                std::lock_guard lock(keywordStopMutex);
                pendingKeywordStop.reset();
            }
            {
                std::lock_guard streamLock(streamedTextMutex);
                streamedText.clear();
            }
            if (auto started =
                    startRecording([&, icon](std::string_view partial) {
                        std::string displayText(partial);
                        std::string ignoredWarning;
                        applyConfiguredRegex(displayText, ignoredWarning);
                        const auto currentSettings = store.state();
                        if (auto kwMatch = matchVoiceControlKeyword(
                                displayText, currentSettings))
                        {
                            displayText = std::move(kwMatch->strippedText);
                            std::lock_guard lock(keywordStopMutex);
                            const auto now = std::chrono::steady_clock::now();
                            if (!pendingKeywordStop ||
                                pendingKeywordStop->mode != kwMatch->mode ||
                                pendingKeywordStop->pressEnter !=
                                    kwMatch->pressEnter ||
                                pendingKeywordStop->matchedText != partial)
                            {
                                pendingKeywordStop = PendingKeywordStop{
                                    kwMatch->mode, kwMatch->pressEnter,
                                    std::string(partial),
                                    now + kKeywordStopDebounce};
                            }
                        }
                        else {
                            std::lock_guard lock(keywordStopMutex);
                            pendingKeywordStop.reset();
                        }
                        showOverlay(icon, displayText, true);
                        if (!options.insertText) {
                            std::lock_guard streamLock(streamedTextMutex);
                            if (zenny::core::replaceStreamedTextInActiveWindow(
                                    streamedText, displayText, {}))
                            {
                                streamedText = displayText;
                            }
                        }
                    });
                !started)
            {
                spdlog::error("[voice] Recording failed: {}", started.error());
                showOverlay("⚠", started.error(), false);
                hideOverlayAfter(2500);
            }
            else {
                spdlog::info("[voice] Recording started ({})", mode);
                showOverlay(icon, overlayText("Recording..."), true);
            }
        };

        auto refreshWakeWord = [&] {
            if (options.noHotkey || recording.recording()) {
                return;
            }
            const auto settings = store.state();
            if (!settings.value("wakeWordEnabled", false)) {
                if (wakeWordService.running()) {
                    wakeWordService.stop();
                }
                return;
            }
            const auto language =
                settings.value("wakeWordLanguage", std::string("zh"));
            const auto wakeWord =
                settings.value("wakeWord", std::string("开始录音"));
            const auto spec = zenny::core::wakeWordModelSpec(language);
            const auto modelDir = resolveModelDir(std::string(spec.dirName));
            if (wakeWordService.running()) {
                if (wakeWordService.activeModelDir() != modelDir ||
                    wakeWordService.activeWakeWord() != wakeWord)
                {
                    wakeWordService.stop();
                }
                else {
                    return;
                }
            }
            const auto now = std::chrono::steady_clock::now();
            if (now < nextWakeRetry) {
                return;
            }
            if (!zenny::core::isWakeWordModelInstalled(modelDir)) {
                nextWakeRetry = now + std::chrono::seconds(2);
                return;
            }
            if (auto started = wakeWordService.start(
                    modelDir, wakeWord, language,
                    [&](std::string_view detected) {
                        spdlog::info("[wake] Detected wake word: {}", detected);
                        pendingWakeStart = true;
                    });
                !started)
            {
                spdlog::error("[wake] Failed to start wake word listener: {}",
                              started.error());
                nextWakeRetry = now + std::chrono::seconds(2);
            }
            else {
                spdlog::info("[wake] Listening for wake word: {}", wakeWord);
            }
        };

        auto refreshHotkey = [&] {
            if (options.noHotkey) {
                return;
            }
            const auto shortcut = store.triggerHotkey();
            if (activeShortcut && *activeShortcut == shortcut) {
                return;
            }
            activeShortcut = shortcut;
            std::string error;
            if (!hotkey) {
                if (!shortcut.empty()) {
                    error = "global hotkeys are not supported on this platform";
                }
            }
            else if (shortcut.empty()) {
                hotkey->stop();
                syncDesktopBinding("zenny_voice_toggle", {});
            }
            else {
                const auto registered = hotkey->start(
                    shortcut,
                    [&, completeRecordingAndOutput] {
                        if (recording.recording()) {
                            completeRecordingAndOutput(std::nullopt);
                            return;
                        }
                        beginVoiceRecording();
                    },
                    "zenny_voice_toggle", "Start or stop voice input");
                if (!registered) {
                    error = registered.error();
                }
                else {
                    syncDesktopBinding("zenny_voice_toggle", shortcut);
                }
            }
            if (!error.empty()) {
                spdlog::error("hotkey: {}", error);
            }
            std::lock_guard resultLock(resultMutex);
            hotkeyError = std::move(error);
        };
        refreshHotkey();
        refreshRevisionHotkey();
        refreshScreenshotHotkey();
        if (hotkey) {
            if (const auto committed = hotkey->commit(); !committed) {
                spdlog::error("hotkeys: {}", committed.error());
            }
        }
        refreshWakeWord();
        std::atomic_bool trayExitRequested = false;
        auto systemTray = (options.noHotkey || options.disableSystemTray)
                              ? nullptr
                              : zenny::core::createSystemTray();
        if (systemTray) {
            const std::string serviceUrl = "http://" + allowedHost;
            systemTray->start("ZenVox", serviceUrl,
                              {[&] { trayExitRequested = true; },
                               configPath.parent_path(), std::string{}});
        }
        if (options.onListening) {
            options.onListening(actualPort);
        }
        spdlog::info("ZenVox listening on http://{} (config: {})", allowedHost,
                     configPath.string());
        if (!options.noHotkey) {
            const auto state = store.state();
            const auto formatShortcut = [&](const char *key) {
                const auto value = state.value(key, std::string{});
                return value.empty() ? std::string("(none)") : value;
            };
            spdlog::info("Hotkeys:");
            spdlog::info("  trigger (start/stop): {}",
                         formatShortcut("triggerHotkey"));
            spdlog::info("  selection revision:   {}",
                         formatShortcut("revisionHotkey"));
            spdlog::info("  screenshot:           {}",
                         formatShortcut("screenshotHotkey"));
        }
        if (!options.transcribeAudio && !options.noHotkey) {
            asrWarmupThread = std::jthread([&] {
                try {
                    std::lock_guard lock(asrMutex);
                    (void)ensureAsr();
                    spdlog::info("[asr] Model preloaded");
                }
                catch (const std::exception &e) {
                    spdlog::warn("[asr] Model preload skipped: {}", e.what());
                }
            });
        }
        while (!stopRequested() && !trayExitRequested.load()) {
            refreshHotkey();
            refreshRevisionHotkey();
            refreshScreenshotHotkey();
            if (screenRecorder && screenRecorder->finished()) {
                screenRecorder->join();
                std::lock_guard lock(screenRecordingMutex);
                if (screenRecorder && screenRecorder->finished()) {
                    screenRecorder.reset();
                }
            }
            if (hotkey) {
                if (const auto committed = hotkey->commit(); !committed) {
                    spdlog::error("hotkeys: {}", committed.error());
                }
            }
            if (pendingWakeStart.exchange(false) && !recording.recording()) {
                beginVoiceRecording();
            }
            refreshWakeWord();
            {
                std::optional<std::pair<std::optional<std::string>, bool>>
                    keywordAction;
                {
                    std::lock_guard lock(keywordStopMutex);
                    if (pendingKeywordStop &&
                        std::chrono::steady_clock::now() >=
                            pendingKeywordStop->deadline)
                    {
                        keywordAction.emplace(
                            std::move(pendingKeywordStop->mode),
                            pendingKeywordStop->pressEnter);
                        pendingKeywordStop.reset();
                    }
                }
                if (keywordAction && recording.recording()) {
                    completeRecordingAndOutput(keywordAction->first,
                                               keywordAction->second);
                }
            }
            std::erase_if(workers, [](Worker &worker) {
                if (!worker.finished->load()) {
                    return false;
                }
                worker.thread.join();
                return true;
            });
            tcp::socket socket(context);
            beast::error_code acceptError;
            acceptor.accept(socket, acceptError);
            if (acceptError == boost::asio::error::would_block ||
                acceptError == boost::asio::error::try_again)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }
            if (acceptError) {
                spdlog::error("accept failed: {}", acceptError.message());
                break;
            }
            setCloseOnExec(socket.native_handle());
            if (!requestSlots.try_acquire()) {
                beast::error_code ignored;
                socket.shutdown(tcp::socket::shutdown_both, ignored);
                socket.close(ignored);
                continue;
            }
            auto finished = std::make_shared<std::atomic_bool>(false);
            std::thread worker(
                [&api, &requestSlots, &asrMutex, &asrService, &hostStreamActive,
                 &hostStreamBytes, &recognizeImage, &speakerMutex, &speaker,
                 &ttsService, &modelInstaller, &store, &configDocument,
                 &options, allowedHost, allowedLocalhost, finished, &recording,
                 &startRecording, &finishRecording, &ensureAsr,
                 &resolveModelDir, &resultMutex, &lastText, &lastError,
                 &hotkeyError, &revisionHotkeyError, &screenshotHotkeyError,
                 &history, &saveHistory](tcp::socket socket) {
                    try {
                        beast::tcp_stream stream(std::move(socket));
                        stream.expires_after(std::chrono::seconds(5));
                        zenny::core::HttpRequestParser parser(8192,
                                                              32 * 1024 * 1024);
                        std::array<char, 16384> buffer;
                        stream.socket().non_blocking(true);
                        const auto deadline = std::chrono::steady_clock::now() +
                                              std::chrono::seconds(5);
                        bool receivedAnyBytes = false;
                        bool idleClosed = false;
                        while (!parser.complete()) {
                            if (std::chrono::steady_clock::now() >= deadline) {
                                if (!receivedAnyBytes) {
                                    idleClosed = true;
                                    break;
                                }
                                throw std::runtime_error("request timed out");
                            }
                            beast::error_code readError;
                            const auto size = stream.read_some(
                                boost::asio::buffer(buffer), readError);
                            if (size > 0) {
                                receivedAnyBytes = true;
                            }
                            if (readError == boost::asio::error::eof &&
                                !receivedAnyBytes)
                            {
                                idleClosed = true;
                                break;
                            }
                            if (readError == boost::asio::error::would_block ||
                                readError == boost::asio::error::try_again)
                            {
                                std::this_thread::sleep_for(
                                    std::chrono::milliseconds(10));
                                continue;
                            }
                            if (readError) {
                                throw boost::system::system_error(readError);
                            }
                            const auto parsed =
                                parser.append({buffer.data(), size});
                            if (!parsed) {
                                if (idleClosed) {
                                    beast::error_code ec;
                                    stream.socket().shutdown(
                                        tcp::socket::shutdown_both, ec);
                                    throw IdleSocketClose{};
                                }
                                stream.socket().non_blocking(false);
                                http::response<http::string_body> response{
                                    http::status::bad_request, 11};
                                response.set(http::field::content_type,
                                             "application/json; charset=utf-8");
                                response.body() = nlohmann::json{
                                    {"success", false},
                                    {"message",
                                     parsed.error()}}.dump();
                                response.prepare_payload();
                                http::write(stream, response);
                                throw std::runtime_error(parsed.error());
                            }
                        }
                        if (idleClosed) {
                            beast::error_code ec;
                            stream.socket().shutdown(tcp::socket::shutdown_both,
                                                     ec);
                            throw IdleSocketClose{};
                        }
                        stream.socket().non_blocking(false);
                        const auto &request = parser.request();
                        http::response<http::string_body> response{
                            http::status::ok, request.version()};
                        response.set(http::field::content_type,
                                     "application/json; charset=utf-8");
                        response.set(http::field::cache_control, "no-store");
                        nlohmann::json result;
                        bool binaryResponse = false;
                        try {
                            const bool browserOrigin =
                                request.find(http::field::origin) !=
                                    request.end() ||
                                request.find("Sec-Fetch-Site") != request.end();
                            const auto origin =
                                std::string(request[http::field::origin]);
                            const bool allowedBrowser =
                                options.allowedOrigin &&
                                origin == *options.allowedOrigin;
                            const auto requestHost =
                                std::string(request[http::field::host]);
                            const auto fetchSite =
                                std::string(request["Sec-Fetch-Site"]);
                            const bool sameOrigin =
                                (origin.empty() &&
                                 fetchSite == "same-origin") ||
                                (origin == "http://" + requestHost &&
                                 (fetchSite.empty() ||
                                  fetchSite == "same-origin"));
                            const auto apiKey =
                                request.target().starts_with("/v1/")
                                    ? store.document()
                                          .at("settings")
                                          .value("apiServerApiKey",
                                                 std::string{})
                                    : std::string{};
                            if ((browserOrigin && !allowedBrowser &&
                                 !sameOrigin) ||
                                requestHost.empty() ||
                                (requestHost != allowedHost &&
                                 requestHost != allowedLocalhost))
                            {
                                response.result(http::status::forbidden);
                                result = {{"success", false},
                                          {"message", "browser-origin requests "
                                                      "are not allowed"}};
                            }
                            else if (allowedBrowser &&
                                     request.method() == http::verb::options)
                            {
                                response.result(http::status::no_content);
                                response.set(
                                    http::field::access_control_allow_origin,
                                    origin);
                                response.set(
                                    http::field::access_control_allow_methods,
                                    "GET, POST, OPTIONS");
                                response.set(
                                    http::field::access_control_allow_headers,
                                    "Content-Type, Authorization");
                                response.set(http::field::vary, "Origin");
                                binaryResponse = true;
                            }
                            else if (!zenny::core::authorizeBearer(
                                         std::string(
                                             request
                                                 [http::field::authorization]),
                                         apiKey))
                            {
                                response.result(http::status::unauthorized);
                                result = {{"error",
                                           {{"message", "Invalid API key"},
                                            {"type", "authentication_error"}}}};
                            }
                            else if (request.method() == http::verb::get &&
                                     (request.target() == "/health" ||
                                      request.target() == "/healthz" ||
                                      request.target() == "/"))
                            {
                                result = {{"success", true},
                                          {"status", "ok"},
                                          {"version", options.version}};
                            }
                            else if (request.method() == http::verb::get &&
                                     request.target() == "/v1/models")
                            {
                                const auto document = store.document();
                                const auto id = document.at("settings")
                                                    .at("asrProviderId")
                                                    .get<std::string>();
                                nlohmann::json models = nlohmann::json::array();
                                const auto &presets = document.at("asrPresets");
                                if (presets.contains(id)) {
                                    models.push_back(
                                        {{"id", id},
                                         {"object", "model"},
                                         {"owned_by", "zenny"},
                                         {"name", presets.at(id).value(
                                                      "name", std::string{})}});
                                }
                                result = {{"object", "list"},
                                          {"data", std::move(models)}};
                            }
                            else if (request.target() ==
                                         "/api/models/install" &&
                                     request.method() == http::verb::get)
                            {
                                const auto state = modelInstaller.status();
                                result = {{"success", true},
                                          {"running", state.running},
                                          {"id", state.id},
                                          {"received", state.received},
                                          {"total", state.total},
                                          {"phase", state.phase},
                                          {"error", state.error}};
                            }
                            else if (request.target() ==
                                         "/api/models/install/cancel" &&
                                     request.method() == http::verb::post)
                            {
                                modelInstaller.cancel();
                                result = {{"success", true}};
                            }
                            else if (request.target() ==
                                         "/api/models/install" &&
                                     request.method() == http::verb::post)
                            {
                                if (!isJsonContentType(std::string(
                                        request[http::field::content_type])))
                                {
                                    response.result(
                                        http::status::unsupported_media_type);
                                    result = {{"success", false},
                                              {"message",
                                               "application/json is required"}};
                                }
                                else {
                                    const auto input =
                                        nlohmann::json::parse(request.body());
                                    const auto id =
                                        input.at("id").get<std::string>();
                                    const auto document = store.document();
                                    const auto &presets =
                                        document.at("asrPresets");
                                    if (!presets.contains(id)) {
                                        throw std::invalid_argument(
                                            "unknown ASR provider");
                                    }
                                    const auto &preset = presets.at(id);
                                    if (preset.value("online", false)) {
                                        throw std::invalid_argument(
                                            "online ASR providers have no "
                                            "model files to install");
                                    }
                                    zenny::core::ModelInstallRequest install;
                                    install.id = id;
                                    install.url =
                                        preset.at("url").get<std::string>();
                                    install.directory =
                                        preset.at("modelDirName")
                                            .get<std::string>();
                                    install.modelsRoot =
                                        options.fallbackModelsDir.value_or(
                                            options.modelsDir.value_or(
                                                zenny::core::appDataDir() /
                                                "models"));
                                    for (const auto &entry :
                                         preset.at("files").items())
                                    {
                                        if (entry.value().is_string() &&
                                            !entry.value()
                                                 .get_ref<const std::string &>()
                                                 .empty())
                                        {
                                            install.requiredFiles.push_back(
                                                entry.value()
                                                    .get<std::string>());
                                        }
                                    }
                                    auto started = modelInstaller.start(
                                        std::move(install));
                                    if (!started) {
                                        throw std::invalid_argument(
                                            started.error());
                                    }
                                    result = {{"success", true}};
                                }
                            }
                            else if (request.target() == "/api/options" &&
                                     request.method() == http::verb::get)
                            {
                                const auto document = store.document();
                                nlohmann::json asr = nlohmann::json::array();
                                for (const auto &[id, preset] :
                                     document.at("asrPresets").items())
                                {
                                    const bool online =
                                        preset.value("online", false);
                                    const auto directory =
                                        resolveModelDir(preset.value(
                                            "modelDirName", std::string{}));
                                    bool installed =
                                        online ||
                                        std::filesystem::is_directory(
                                            directory);
                                    for (const auto &file :
                                         preset
                                             .value("files",
                                                    nlohmann::json::object())
                                             .items())
                                    {
                                        if (file.value().is_string() &&
                                            !file.value()
                                                 .get_ref<const std::string &>()
                                                 .empty() &&
                                            !std::filesystem::exists(
                                                directory /
                                                file.value()
                                                    .get<std::string>()))
                                        {
                                            installed = false;
                                        }
                                    }
                                    asr.push_back(
                                        {{"id", id},
                                         {"name", preset.value("name", id)},
                                         {"online", online},
                                         {"installed", installed}});
                                }
                                nlohmann::json llm = nlohmann::json::array();
                                for (const auto &[id, preset] :
                                     document.at("llmPresets").items())
                                {
                                    llm.push_back(
                                        {{"id", id},
                                         {"name", preset.value("name", id)}});
                                }
                                result = {{"success", true},
                                          {"asr", std::move(asr)},
                                          {"llm", std::move(llm)}};
                            }
                            else if (request.target() == "/api/config/llm" &&
                                     request.method() == http::verb::get)
                            {
                                const auto document = store.document();
                                const auto id = document.at("settings")
                                                    .at("llmProviderId")
                                                    .get<std::string>();
                                const auto &provider =
                                    document.at("llmPresets").at(id);
                                result = {
                                    {"success", true},
                                    {"data",
                                     {{"id", id},
                                      {"endpoint",
                                       provider.value("endpoint",
                                                      std::string{})},
                                      {"model", provider.value("currentModel",
                                                               std::string{})},
                                      {"apiKeyConfigured",
                                       !provider.value("apiKey", std::string{})
                                            .empty()}}}};
                            }
                            else if (request.target() == "/api/config/llm" &&
                                     request.method() == http::verb::post)
                            {
                                if (!isJsonContentType(std::string(
                                        request[http::field::content_type])))
                                {
                                    response.result(
                                        http::status::unsupported_media_type);
                                    result = {{"success", false},
                                              {"message",
                                               "application/json is required"}};
                                }
                                else {
                                    const auto input =
                                        nlohmann::json::parse(request.body());
                                    zenny::core::LlmProviderUpdate update{
                                        input.at("endpoint").get<std::string>(),
                                        input.at("model").get<std::string>(),
                                        std::nullopt};
                                    if (input.contains("apiKey")) {
                                        update.apiKey = input.at("apiKey")
                                                            .get<std::string>();
                                    }
                                    auto saved =
                                        store.updateLlmProvider(update);
                                    if (!saved) {
                                        throw std::invalid_argument(
                                            saved.error());
                                    }
                                    result = {{"success", true}};
                                }
                            }
                            else if (request.method() == http::verb::post &&
                                     request.target() == "/api/chat")
                            {
                                if (!isJsonContentType(std::string(
                                        request[http::field::content_type])))
                                {
                                    response.result(
                                        http::status::unsupported_media_type);
                                    result = {{"success", false},
                                              {"message",
                                               "application/json is required"}};
                                }
                                else {
                                    const auto args =
                                        nlohmann::json::parse(request.body());
                                    const auto &input = args.at("messages");
                                    if (!input.is_array() || input.empty() ||
                                        input.size() > 100)
                                    {
                                        throw std::invalid_argument(
                                            "chat requires 1 to 100 messages");
                                    }
                                    std::vector<zenny::core::ChatMessage>
                                        messages;
                                    for (const auto &message : input) {
                                        messages.push_back(
                                            {message.at("role")
                                                 .get<std::string>(),
                                             message.at("content")
                                                 .get<std::string>()});
                                    }
                                    const auto document = store.document();
                                    const auto &settings =
                                        document.at("settings");
                                    const auto &provider =
                                        document.at("llmPresets")
                                            .at(settings.at("llmProviderId")
                                                    .get<std::string>());
                                    zenny::core::LlmConfig llm{
                                        provider.value("endpoint",
                                                       std::string{}),
                                        provider.value("currentModel",
                                                       std::string{}),
                                        provider.value("apiKey", std::string{}),
                                        {},
                                        {},
                                        provider.value("managedLocalService",
                                                       false)};
                                    const auto chatOptions =
                                        zenny::core::chatOptionsFromSettings(
                                            settings);
                                    zenny::core::CprHttpClient client;
                                    auto reply = zenny::core::chat(
                                        client, llm, messages, &api, {},
                                        chatOptions);
                                    if (!reply) {
                                        throw std::runtime_error(reply.error());
                                    }
                                    result = {{"success", true},
                                              {"text", reply->text},
                                              {"configUpdated",
                                               reply->configUpdated}};
                                }
                            }
                            else if (request.method() == http::verb::post &&
                                     request.target() == "/api/polish")
                            {
                                if (!isJsonContentType(std::string(
                                        request[http::field::content_type])))
                                {
                                    response.result(
                                        http::status::unsupported_media_type);
                                    result = {{"success", false},
                                              {"message",
                                               "application/json is required"}};
                                }
                                else {
                                    const auto args =
                                        nlohmann::json::parse(request.body());
                                    const auto text =
                                        args.at("text").get<std::string>();
                                    auto context =
                                        args.value("context", std::string{});
                                    const auto document = store.document();
                                    const auto &settings =
                                        document.at("settings");
                                    if (args.value("capture_context", false)) {
                                        bool captured = false;
                                        if (settings.value(
                                                "preferAccessibilityOverOcr",
                                                true))
                                        {
                                            auto uiaText = zenny::core::
                                                readContextWindowText();
                                            if (uiaText && !uiaText->empty()) {
                                                context = std::move(*uiaText);
                                                captured = true;
                                            }
                                        }
                                        if (!captured) {
                                            auto image = zenny::core::
                                                captureContextWindow();
                                            if (!image) {
                                                throw std::runtime_error(
                                                    image.error());
                                            }
                                            context =
                                                recognizeImage(*image).text;
                                        }
                                    }
                                    zenny::core::CprHttpClient http;
                                    auto filtered = filterContextText(
                                        std::move(context),
                                        settings.value("ocrEnglishWordsOnly",
                                                       false));
                                    if (!filtered) {
                                        throw std::runtime_error(
                                            filtered.error());
                                    }
                                    context = std::move(*filtered);
                                    context = zenny::core::excludeContextTerms(
                                        context, text);
                                    const auto &provider =
                                        document.at("llmPresets")
                                            .at(settings.at("llmProviderId")
                                                    .get<std::string>());
                                    zenny::core::LlmConfig llm{
                                        provider.value("endpoint",
                                                       std::string{}),
                                        provider.value("currentModel",
                                                       std::string{}),
                                        provider.value("apiKey", std::string{}),
                                        settings.value("llmSystemPrompt",
                                                       std::string{}),
                                        settings.value("llmUserPrompt",
                                                       std::string{}),
                                        provider.value("managedLocalService",
                                                       false)};
                                    std::string hotwords;
                                    for (const auto &word : settings.value(
                                             "hotwords",
                                             nlohmann::json::array()))
                                    {
                                        if (!word.is_string()) {
                                            continue;
                                        }
                                        if (!hotwords.empty()) {
                                            hotwords += ' ';
                                        }
                                        hotwords += word.get<std::string>();
                                    }
                                    const auto polished =
                                        zenny::core::polishText(
                                            http, llm, text, context, hotwords);
                                    if (!polished) {
                                        throw std::runtime_error(
                                            polished.error());
                                    }
                                    saveHistory(polished->text);
                                    result = {{"success", true},
                                              {"text", polished->text},
                                              {"context", context}};
                                }
                            }
                            else if (request.method() == http::verb::post &&
                                     request.target() == "/api/ocr/context")
                            {
                                const auto image =
                                    zenny::core::captureContextWindow();
                                if (!image) {
                                    throw std::runtime_error(image.error());
                                }
                                const auto recognized = recognizeImage(*image);
                                nlohmann::json regions =
                                    nlohmann::json::array();
                                for (const auto &region : recognized.regions) {
                                    regions.push_back(
                                        {{"text", region.text},
                                         {"x", region.x},
                                         {"y", region.y},
                                         {"width", region.width},
                                         {"height", region.height}});
                                }
                                result = {{"success", true},
                                          {"text", recognized.text},
                                          {"regions", regions}};
                            }
                            else if (request.method() == http::verb::post &&
                                     request.target() == "/v1/audio/speech")
                            {
                                if (!isJsonContentType(std::string(
                                        request[http::field::content_type])))
                                {
                                    response.result(
                                        http::status::unsupported_media_type);
                                    result = {
                                        {"error",
                                         {{"message",
                                           "application/json is required"}}}};
                                }
                                else {
                                    const auto args =
                                        nlohmann::json::parse(request.body());
                                    auto text =
                                        args.value("input", std::string{});
                                    auto format = args.value(
                                        "response_format", std::string("pcm"));
                                    const auto trim = [](std::string &value) {
                                        const auto first =
                                            value.find_first_not_of(" \t\r\n");
                                        if (first == std::string::npos) {
                                            value.clear();
                                            return;
                                        }
                                        value = value.substr(
                                            first,
                                            value.find_last_not_of(" \t\r\n") -
                                                first + 1);
                                    };
                                    trim(text);
                                    trim(format);
                                    std::ranges::transform(
                                        format, format.begin(),
                                        [](unsigned char c) {
                                            return static_cast<char>(
                                                std::tolower(c));
                                        });
                                    if (format.empty()) {
                                        format = "pcm";
                                    }
                                    const auto speed = std::clamp(
                                        args.value("speed", 1.0F), 0.25F, 4.0F);
                                    if (text.empty() ||
                                        (format != "pcm" && format != "wav" &&
                                         format != "mp3"))
                                    {
                                        throw std::invalid_argument(
                                            "invalid input or response_format");
                                    }
                                    const auto settings =
                                        store.document().at("settings");
                                    const auto provider = settings.value(
                                        "ttsProvider", std::string("edge"));
                                    std::vector<std::uint8_t> pcm;
                                    if (provider == "edge") {
                                        auto voice =
                                            args.value("voice", std::string{});
                                        if (voice.empty() || voice == "alloy" ||
                                            voice == "echo" ||
                                            voice == "fable" ||
                                            voice == "onyx" ||
                                            voice == "nova" ||
                                            voice == "shimmer")
                                        {
                                            voice = settings.value(
                                                "ttsEdgeVoice",
                                                std::string(
                                                    "zh-CN-XiaoxiaoNeural"));
                                        }
                                        pcm = zenny::core::edgeSynthesizePcm(
                                            text, voice, speed);
                                    }
                                    else if (provider == "melo") {
                                        const auto model = settings.value(
                                            "ttsMeloModelDirName",
                                            std::string("vits-melo-tts-zh_en"));
                                        const auto audio =
                                            ttsService.synthesizeAudio(
                                                resolveModelDir(model), text,
                                                speed);
                                        pcm = zenny::core::resampleFloatToPcm16(
                                            audio.samples, audio.sampleRate,
                                            24000);
                                    }
                                    else {
                                        throw std::invalid_argument(
                                            "unsupported TTS provider");
                                    }
                                    if (format == "wav") {
                                        auto wav = zenny::core::encodePcm16Wav(
                                            pcm, 24000, 1);
                                        if (!wav) {
                                            throw std::runtime_error(
                                                wav.error());
                                        }
                                        pcm = std::move(*wav);
                                        response.set(http::field::content_type,
                                                     "audio/wav");
                                    }
                                    else if (format == "mp3") {
                                        auto mp3 = zenny::core::encodeAudio(
                                            pcm, 24000, 1,
                                            zenny::core::AudioExportFormat::
                                                Mp3);
                                        if (!mp3) {
                                            throw std::runtime_error(
                                                mp3.error());
                                        }
                                        pcm = std::move(*mp3);
                                        response.set(http::field::content_type,
                                                     "audio/mpeg");
                                    }
                                    else {
                                        response.set(http::field::content_type,
                                                     "audio/pcm; rate=24000; "
                                                     "bits=16; channels=1");
                                    }
                                    response.body().assign(
                                        reinterpret_cast<const char *>(
                                            pcm.data()),
                                        pcm.size());
                                    binaryResponse = true;
                                }
                            }
                            else if (request.method() == http::verb::post &&
                                     request.target() == "/api/speech")
                            {
                                if (!isJsonContentType(std::string(
                                        request[http::field::content_type])))
                                {
                                    response.result(
                                        http::status::unsupported_media_type);
                                    result = {{"success", false},
                                              {"message",
                                               "application/json is required"}};
                                }
                                else {
                                    const auto args =
                                        nlohmann::json::parse(request.body());
                                    const auto text =
                                        args.at("text").get<std::string>();
                                    const float speed =
                                        args.value("speed", 1.0F);
                                    const auto settings =
                                        store.document().at("settings");
                                    const auto provider = args.value(
                                        "provider",
                                        settings.value("ttsProvider",
                                                       std::string("edge")));
                                    if (provider == "edge") {
                                        const auto voice = args.value(
                                            "voice",
                                            settings.value(
                                                "ttsEdgeVoice",
                                                std::string(
                                                    "zh-CN-XiaoxiaoNeural")));
                                        const auto audio =
                                            zenny::core::edgeSynthesize(
                                                text, voice, speed);
                                        response.set(http::field::content_type,
                                                     "audio/mpeg");
                                        response.body().assign(
                                            reinterpret_cast<const char *>(
                                                audio.data()),
                                            audio.size());
                                        binaryResponse = true;
                                    }
                                    else if (provider == "melo") {
                                        const auto model = settings.value(
                                            "ttsMeloModelDirName",
                                            std::string("vits-melo-tts-zh_en"));
                                        const auto audio =
                                            ttsService.synthesize(
                                                resolveModelDir(model), text,
                                                speed);
                                        response.set(http::field::content_type,
                                                     "audio/wav");
                                        response.body().assign(
                                            reinterpret_cast<const char *>(
                                                audio.data()),
                                            audio.size());
                                        binaryResponse = true;
                                    }
                                    else {
                                        throw std::invalid_argument(
                                            "unsupported TTS provider: " +
                                            provider);
                                    }
                                }
                            }
                            else if (request.method() == http::verb::get &&
                                     request.target() == "/api/recording")
                            {
                                std::lock_guard lock(resultMutex);
                                result = {{"success", true},
                                          {"recording", recording.recording()},
                                          {"text", lastText},
                                          {"error", lastError},
                                          {"hotkey_error", hotkeyError},
                                          {"revision_hotkey_error",
                                           revisionHotkeyError},
                                          {"screenshot_hotkey_error",
                                           screenshotHotkeyError}};
                            }
                            else if (request.method() == http::verb::post &&
                                     request.target() == "/api/recording/start")
                            {
                                const auto started = startRecording();
                                if (!started) {
                                    response.result(http::status::conflict);
                                }
                                result = {{"success", started.has_value()},
                                          {"message",
                                           started ? "" : started.error()}};
                            }
                            else if (request.method() == http::verb::post &&
                                     request.target() == "/api/recording/stop")
                            {
                                const auto error = finishRecording();
                                if (!error.empty()) {
                                    response.result(
                                        http::status::service_unavailable);
                                }
                                std::lock_guard lock(resultMutex);
                                result = {
                                    {"success", error.empty()},
                                    {"message", error},
                                    {"text", error.empty() ? lastText : ""}};
                            }
                            else if (request.method() == http::verb::post &&
                                     request.target() ==
                                         "/api/transcribe/stream/start")
                            {
                                std::lock_guard lock(asrMutex);
                                if (options.streamingRecognizer) {
                                    if (hostStreamActive) {
                                        throw std::runtime_error(
                                            "streaming session already active");
                                    }
                                    auto started =
                                        options.streamingRecognizer->start(
                                            options.cancellation);
                                    if (!started) {
                                        throw std::runtime_error(
                                            started.error());
                                    }
                                    hostStreamActive = true;
                                    hostStreamBytes = 0;
                                }
                                else {
                                    ensureAsr().startStream();
                                }
                                result = {{"success", true},
                                          {"sample_rate", 16000},
                                          {"channels", 1},
                                          {"format", "pcm_s16le"}};
                            }
                            else if (request.method() == http::verb::post &&
                                     request.target() ==
                                         "/api/transcribe/stream/audio")
                            {
                                const auto type = std::string(
                                    request[http::field::content_type]);
                                if (type != "application/octet-stream") {
                                    response.result(
                                        http::status::unsupported_media_type);
                                    result = {{"success", false},
                                              {"message",
                                               "application/octet-stream "
                                               "is required"}};
                                }
                                else {
                                    std::lock_guard lock(asrMutex);
                                    const auto *bytes =
                                        reinterpret_cast<const std::uint8_t *>(
                                            request.body().data());
                                    std::string partial;
                                    if (options.streamingRecognizer) {
                                        if (!hostStreamActive) {
                                            throw std::runtime_error(
                                                "no active streaming session");
                                        }
                                        if (request.body().empty() ||
                                            request.body().size() % 2 != 0 ||
                                            request.body().size() >
                                                16000 * 2 * 30)
                                        {
                                            throw std::invalid_argument(
                                                "stream chunk must be 16 kHz "
                                                "mono PCM16 and at most 30 "
                                                "seconds");
                                        }
                                        if (hostStreamBytes +
                                                request.body().size() >
                                            16000 * 2 * 60 * 10)
                                        {
                                            throw std::invalid_argument(
                                                "stream exceeds 10 minutes");
                                        }
                                        auto accepted =
                                            options.streamingRecognizer->accept(
                                                {bytes, request.body().size()},
                                                options.cancellation);
                                        if (!accepted) {
                                            throw std::runtime_error(
                                                accepted.error());
                                        }
                                        hostStreamBytes +=
                                            request.body().size();
                                        partial = std::move(*accepted);
                                    }
                                    else {
                                        if (!asrService ||
                                            !asrService->streaming())
                                        {
                                            throw std::runtime_error(
                                                "no active streaming session");
                                        }
                                        partial = asrService->acceptStream(
                                            {bytes, request.body().size()});
                                    }
                                    result = {{"success", true},
                                              {"text", partial},
                                              {"final", false}};
                                }
                            }
                            else if (request.method() == http::verb::post &&
                                     request.target() ==
                                         "/api/transcribe/stream/cancel")
                            {
                                std::lock_guard lock(asrMutex);
                                if (options.streamingRecognizer) {
                                    if (!hostStreamActive) {
                                        throw std::runtime_error(
                                            "no active streaming session");
                                    }
                                    options.streamingRecognizer->cancel();
                                    hostStreamActive = false;
                                }
                                else {
                                    if (!asrService ||
                                        !asrService->streaming()) {
                                        throw std::runtime_error(
                                            "no active streaming session");
                                    }
                                    asrService->cancelStream();
                                }
                                result = {{"success", true}};
                            }
                            else if (request.method() == http::verb::post &&
                                     request.target() ==
                                         "/api/transcribe/stream/finish")
                            {
                                std::lock_guard lock(asrMutex);
                                std::string text;
                                if (options.streamingRecognizer) {
                                    if (!hostStreamActive) {
                                        throw std::runtime_error(
                                            "no active streaming session");
                                    }
                                    auto finished =
                                        options.streamingRecognizer->finish(
                                            options.cancellation);
                                    hostStreamActive = false;
                                    if (!finished) {
                                        options.streamingRecognizer->cancel();
                                        throw std::runtime_error(
                                            finished.error());
                                    }
                                    text = std::move(*finished);
                                }
                                else {
                                    if (!asrService ||
                                        !asrService->streaming()) {
                                        throw std::runtime_error(
                                            "no active streaming session");
                                    }
                                    text = asrService->finishStream();
                                }
                                saveHistory(text);
                                result = {{"success", true},
                                          {"text", text},
                                          {"final", true}};
                            }
                            else if (request.method() == http::verb::post &&
                                     request.target() ==
                                         "/v1/audio/transcriptions")
                            {
                                const auto boundary =
                                    zenny::core::multipartBoundary(std::string(
                                        request[http::field::content_type]));
                                if (!boundary) {
                                    response.result(http::status::bad_request);
                                    result = {
                                        {"error",
                                         {{"message",
                                           "Expected multipart/form-data"}}}};
                                }
                                else {
                                    const auto *data =
                                        reinterpret_cast<const std::uint8_t *>(
                                            request.body().data());
                                    const auto fields =
                                        zenny::core::parseMultipart(
                                            {data, request.body().size()},
                                            *boundary);
                                    const zenny::core::MultipartField *file =
                                        nullptr;
                                    std::string format = "json";
                                    std::string language;
                                    if (fields) {
                                        for (const auto &field : *fields) {
                                            if (field.name == "file") {
                                                file = &field;
                                            }
                                            else if (field.name ==
                                                     "response_format")
                                            {
                                                format.assign(
                                                    field.data.begin(),
                                                    field.data.end());
                                            }
                                            else if (field.name == "language") {
                                                language.assign(
                                                    field.data.begin(),
                                                    field.data.end());
                                            }
                                        }
                                    }
                                    if (!fields || !file ||
                                        file->data.empty()) {
                                        response.result(
                                            http::status::bad_request);
                                        result = {
                                            {"error",
                                             {{"message", "Missing or invalid "
                                                          "audio file"}}}};
                                    }
                                    else {
                                        zenny::core::ServiceTranscription
                                            transcript;
                                        if (options.transcribeAudio) {
                                            auto hostResult =
                                                options.transcribeAudio(
                                                    file->data,
                                                    options.cancellation);
                                            if (!hostResult) {
                                                throw HostServiceError(
                                                    hostResult.error());
                                            }
                                            transcript = std::move(*hostResult);
                                        }
                                        else {
                                            const auto decoded = zenny::core::
                                                decodeRecognitionAudio(
                                                    file->data);
                                            if (!decoded) {
                                                throw std::runtime_error(
                                                    decoded.error());
                                            }
                                            transcript.duration =
                                                static_cast<double>(
                                                    decoded->samples.size()) /
                                                decoded->sampleRate;
                                            std::lock_guard lock(asrMutex);
                                            transcript.text =
                                                ensureAsr().transcribePcm(
                                                    decoded->samples,
                                                    decoded->sampleRate);
                                        }
                                        const auto &text = transcript.text;
                                        saveHistory(text);
                                        if (format == "text") {
                                            response.set(
                                                http::field::content_type,
                                                "text/plain; charset=utf-8");
                                            response.body() = text;
                                            binaryResponse = true;
                                        }
                                        else if (format == "verbose_json") {
                                            if (!transcript.language.empty()) {
                                                language = transcript.language;
                                            }
                                            if (language.empty()) {
                                                const auto document =
                                                    store.document();
                                                const auto &settings =
                                                    document.at("settings");
                                                const auto id =
                                                    settings.at("asrProviderId")
                                                        .get<std::string>();
                                                language =
                                                    document.at("asrPresets")
                                                        .at(id)
                                                        .value("languages",
                                                               std::string{});
                                            }
                                            result = {
                                                {"task", "transcribe"},
                                                {"language", language},
                                                {"duration",
                                                 transcript.duration},
                                                {"text", text},
                                                {"segments",
                                                 nlohmann::json::array()}};
                                        }
                                        else {
                                            result = {{"text", text}};
                                        }
                                    }
                                }
                            }
                            else if (request.method() == http::verb::post &&
                                     request.target() == "/api/transcribe")
                            {
                                const auto contentType = std::string(
                                    request[http::field::content_type]);
                                if (!contentType.starts_with("audio/") &&
                                    contentType != "application/octet-stream" &&
                                    contentType != "video/mp4")
                                {
                                    response.result(
                                        http::status::unsupported_media_type);
                                    result = {
                                        {"success", false},
                                        {"message",
                                         "an audio content type is required"}};
                                }
                                else {
                                    try {
                                        const auto *bytes = reinterpret_cast<
                                            const std::uint8_t *>(
                                            request.body().data());
                                        std::string text;
                                        if (options.transcribeAudio) {
                                            auto hostResult =
                                                options.transcribeAudio(
                                                    {bytes,
                                                     request.body().size()},
                                                    options.cancellation);
                                            if (!hostResult) {
                                                throw std::runtime_error(
                                                    hostResult.error());
                                            }
                                            text = std::move(hostResult->text);
                                        }
                                        else {
                                            std::lock_guard lock(asrMutex);
                                            text = ensureAsr().transcribeAudio(
                                                {bytes, request.body().size()});
                                        }
                                        saveHistory(text);
                                        result = {{"success", true},
                                                  {"text", text}};
                                    }
                                    catch (const std::exception &e) {
                                        response.result(
                                            http::status::service_unavailable);
                                        result = {{"success", false},
                                                  {"message", e.what()}};
                                    }
                                }
                            }
                            else if (request.method() == http::verb::post &&
                                     request.target() == "/api/diarize")
                            {
                                const auto contentType = std::string(
                                    request[http::field::content_type]);
                                if (!contentType.starts_with("audio/") &&
                                    contentType != "application/octet-stream" &&
                                    contentType != "video/mp4")
                                {
                                    response.result(
                                        http::status::unsupported_media_type);
                                    result = {
                                        {"success", false},
                                        {"message",
                                         "an audio content type is required"}};
                                }
                                else {
                                    const auto *bytes =
                                        reinterpret_cast<const std::uint8_t *>(
                                            request.body().data());
                                    const std::span<const std::uint8_t> encoded{
                                        bytes, request.body().size()};
                                    const auto decoded =
                                        zenny::core::decodeRecognitionAudio(
                                            encoded, 16000);
                                    if (!decoded) {
                                        throw std::runtime_error(
                                            decoded.error());
                                    }
                                    std::vector<float> audio;
                                    audio.reserve(decoded->samples.size());
                                    for (const auto sample : decoded->samples) {
                                        audio.push_back(sample / 32768.0F);
                                    }
                                    const auto speakerModelDir =
                                        resolveModelDir(
                                            "sherpa-onnx-campplus-zh-cn-16k-"
                                            "common");
                                    std::lock_guard lock(speakerMutex);
                                    if (!speaker) {
                                        auto created = zenny::core::
                                            SpeakerEmbedding::create(
                                                speakerModelDir /
                                                "3dspeaker_speech_campplus_sv_"
                                                "zh-cn_16k-common.onnx");
                                        if (!created) {
                                            throw std::runtime_error(
                                                created.error());
                                        }
                                        speaker = std::move(*created);
                                    }
                                    const auto vad =
                                        resolveModelDir(
                                            "sherpa-onnx-silero-vad") /
                                        "silero_vad.onnx";
                                    const auto segments = speaker->diarize(
                                        audio, 16000, 0.55F,
                                        std::filesystem::is_regular_file(vad)
                                            ? std::optional(vad)
                                            : std::nullopt);
                                    auto jsonSegments = nlohmann::json::array();
                                    for (const auto &segment : segments) {
                                        jsonSegments.push_back(
                                            {{"startMs", segment.startMs},
                                             {"endMs", segment.endMs},
                                             {"speakerId", segment.speakerId}});
                                    }
                                    result = {
                                        {"success", true},
                                        {"segments", std::move(jsonSegments)}};
                                }
                            }
                            else if (request.method() == http::verb::post &&
                                     (request.target() == "/v1/ocr" ||
                                      request.target() == "/v1/images/ocr"))
                            {
                                const auto boundary =
                                    zenny::core::multipartBoundary(std::string(
                                        request[http::field::content_type]));
                                if (!boundary) {
                                    response.result(http::status::bad_request);
                                    result = {
                                        {"error",
                                         {{"message",
                                           "Expected multipart/form-data"}}}};
                                }
                                else {
                                    const auto *data =
                                        reinterpret_cast<const std::uint8_t *>(
                                            request.body().data());
                                    const auto fields =
                                        zenny::core::parseMultipart(
                                            {data, request.body().size()},
                                            *boundary);
                                    const zenny::core::MultipartField *file =
                                        nullptr;
                                    std::string format = "json";
                                    if (fields) {
                                        for (const auto &field : *fields) {
                                            if (field.name == "file") {
                                                file = &field;
                                            }
                                            else if (field.name ==
                                                     "response_format")
                                            {
                                                format.assign(
                                                    field.data.begin(),
                                                    field.data.end());
                                            }
                                        }
                                    }
                                    if (!fields || !file ||
                                        file->data.empty() ||
                                        (format != "json" && format != "text" &&
                                         format != "verbose_json"))
                                    {
                                        response.result(
                                            http::status::bad_request);
                                        result = {{"error",
                                                   {{"message",
                                                     "Invalid image file or "
                                                     "response format"}}}};
                                    }
                                    else {
                                        const auto recognized =
                                            recognizeImage(file->data);
                                        if (format == "text") {
                                            response.set(
                                                http::field::content_type,
                                                "text/plain; charset=utf-8");
                                            response.body() = recognized.text;
                                            binaryResponse = true;
                                        }
                                        else if (format == "verbose_json") {
                                            result = {
                                                {"text", recognized.text},
                                                {"width", recognized.width},
                                                {"height", recognized.height}};
                                        }
                                        else {
                                            result = {
                                                {"text", recognized.text}};
                                        }
                                    }
                                }
                            }
                            else if (request.method() == http::verb::post &&
                                     request.target() == "/api/ocr")
                            {
                                const auto contentType = std::string(
                                    request[http::field::content_type]);
                                if (contentType != "image/png" &&
                                    contentType != "image/jpeg" &&
                                    contentType != "image/bmp")
                                {
                                    response.result(
                                        http::status::unsupported_media_type);
                                    result = {{"success", false},
                                              {"message",
                                               "image/png, image/jpeg, or "
                                               "image/bmp is required"}};
                                }
                                else {
                                    try {
                                        const auto *bytes = reinterpret_cast<
                                            const std::uint8_t *>(
                                            request.body().data());
                                        const auto recognized = recognizeImage(
                                            {bytes, request.body().size()});
                                        nlohmann::json regions =
                                            nlohmann::json::array();
                                        for (const auto &region :
                                             recognized.regions)
                                        {
                                            regions.push_back(
                                                {{"text", region.text},
                                                 {"x", region.x},
                                                 {"y", region.y},
                                                 {"width", region.width},
                                                 {"height", region.height}});
                                        }
                                        result = {{"success", true},
                                                  {"text", recognized.text},
                                                  {"regions", regions}};
                                    }
                                    catch (const std::exception &e) {
                                        response.result(
                                            http::status::service_unavailable);
                                        result = {{"success", false},
                                                  {"message", e.what()}};
                                    }
                                }
                            }
                            else if (request.method() == http::verb::get &&
                                     request.target() == "/api/state")
                            {
                                const auto r = api.execute("get_app_state", {});
                                result = {
                                    {"success", r.has_value()},
                                    {"data",
                                     r ? r->data : nlohmann::json::object()}};
                            }
                            else if ((request.method() == http::verb::get &&
                                      request.target() == "/api/history") ||
                                     (request.method() == http::verb::post &&
                                      request.target() == "/api/history/list"))
                            {
                                int offset = 0;
                                int limit = 100;
                                std::string query;
                                if (request.method() == http::verb::post) {
                                    if (!isJsonContentType(std::string(
                                            request
                                                [http::field::content_type])))
                                    {
                                        response.result(
                                            http::status::
                                                unsupported_media_type);
                                        result = {
                                            {"success", false},
                                            {"message",
                                             "application/json is required"}};
                                    }
                                    else {
                                        const auto args = nlohmann::json::parse(
                                            request.body());
                                        offset = args.value("offset", 0);
                                        limit = args.value("limit", 100);
                                        query =
                                            args.value("query", std::string{});
                                    }
                                }
                                if (response.result() == http::status::ok) {
                                    if (offset < 0 || limit < 1 ||
                                        limit > 1000) {
                                        throw std::invalid_argument(
                                            "history offset must be "
                                            "nonnegative and limit must be "
                                            "1..1000");
                                    }
                                    auto entries = (*history)->search(
                                        query, offset, limit);
                                    if (!entries) {
                                        response.result(
                                            http::status::
                                                internal_server_error);
                                        result = {{"success", false},
                                                  {"message", entries.error()}};
                                    }
                                    else {
                                        auto rows = nlohmann::json::array();
                                        for (const auto &entry : *entries) {
                                            rows.push_back(
                                                {{"id", entry.id},
                                                 {"text", entry.text},
                                                 {"createdAt",
                                                  entry.createdAt}});
                                        }
                                        result = {{"success", true},
                                                  {"entries", std::move(rows)}};
                                    }
                                }
                            }
                            else if (request.method() == http::verb::post &&
                                     (request.target() ==
                                          "/api/history/update" ||
                                      request.target() ==
                                          "/api/history/delete" ||
                                      request.target() == "/api/history/clear"))
                            {
                                if (!isJsonContentType(std::string(
                                        request[http::field::content_type])))
                                {
                                    response.result(
                                        http::status::unsupported_media_type);
                                    result = {{"success", false},
                                              {"message",
                                               "application/json is required"}};
                                }
                                else {
                                    const auto args =
                                        nlohmann::json::parse(request.body());
                                    std::expected<void, std::string> changed;
                                    if (request.target() ==
                                        "/api/history/clear") {
                                        if (!args.value("confirmed", false)) {
                                            throw std::invalid_argument(
                                                "history clear requires "
                                                "confirmed=true");
                                        }
                                        changed = (*history)->clear();
                                    }
                                    else {
                                        const int id = args.at("id").get<int>();
                                        if (id <= 0) {
                                            throw std::invalid_argument(
                                                "history id must be positive");
                                        }
                                        if (request.target() ==
                                            "/api/history/delete")
                                        {
                                            changed = (*history)->remove(id);
                                        }
                                        else {
                                            const auto text =
                                                args.at("text")
                                                    .get<std::string>();
                                            if (text.empty()) {
                                                throw std::invalid_argument(
                                                    "history text must not be "
                                                    "empty");
                                            }
                                            changed =
                                                (*history)->update(id, text);
                                        }
                                    }
                                    if (!changed) {
                                        response.result(
                                            http::status::
                                                internal_server_error);
                                        result = {{"success", false},
                                                  {"message", changed.error()}};
                                    }
                                    else {
                                        result = {{"success", true}};
                                    }
                                }
                            }
                            else if (request.method() == http::verb::get &&
                                     request.target() == "/api/tools")
                            {
                                result = {
                                    {"success", true},
                                    {"data",
                                     {{"get_app_state", "GET /api/state"},
                                      {"history", "GET /api/history"},
                                      {"history_list",
                                       "POST /api/history/list"},
                                      {"history_update",
                                       "POST /api/history/update"},
                                      {"history_delete",
                                       "POST /api/history/delete"},
                                      {"history_clear",
                                       "POST /api/history/clear"},
                                      {"update_config", "POST /api/config"},
                                      {"reset_config",
                                       "POST /api/config/reset"},
                                      {"transcribe", "POST /api/transcribe"},
                                      {"stream_start",
                                       "POST /api/transcribe/stream/start"},
                                      {"stream_audio",
                                       "POST /api/transcribe/stream/audio"},
                                      {"stream_finish",
                                       "POST /api/transcribe/stream/finish"},
                                      {"stream_cancel",
                                       "POST /api/transcribe/stream/cancel"},
                                      {"ocr", "POST /api/ocr"},
                                      {"ocr_context", "POST /api/ocr/context"},
                                      {"diarize", "POST /api/diarize"},
                                      {"polish", "POST /api/polish"},
                                      {"speech", "POST /api/speech"},
                                      {"recording", "GET /api/recording"},
                                      {"start_recording",
                                       "POST /api/recording/start"},
                                      {"stop_recording",
                                       "POST /api/recording/stop"}}}};
                            }
                            else if (request.method() == http::verb::get &&
                                     request.target() == "/api/config")
                            {
                                const auto r = api.execute("get_app_state", {});
                                result = {
                                    {"success", r.has_value()},
                                    {"data",
                                     r ? r->data : nlohmann::json::object()}};
                            }
                            else if (request.method() == http::verb::post &&
                                     request.target() == "/api/config")
                            {
                                const auto contentType = std::string(
                                    request[http::field::content_type]);
                                if (!isJsonContentType(contentType)) {
                                    response.result(
                                        http::status::unsupported_media_type);
                                    result = {{"success", false},
                                              {"message",
                                               "application/json is required"}};
                                }
                                else {
                                    const auto r = api.execute(
                                        "update_config",
                                        nlohmann::json::parse(request.body()));
                                    result = {
                                        {"success", r.has_value()},
                                        {"message", r ? r->message : r.error()},
                                        {"data", r ? r->data
                                                   : nlohmann::json::object()}};
                                    if (!r) {
                                        response.result(
                                            http::status::bad_request);
                                    }
                                }
                            }
                            else if (request.method() == http::verb::post &&
                                     request.target() == "/api/config/reset")
                            {
                                const auto contentType = std::string(
                                    request[http::field::content_type]);
                                if (!isJsonContentType(contentType)) {
                                    response.result(
                                        http::status::unsupported_media_type);
                                    result = {{"success", false},
                                              {"message",
                                               "application/json is required"}};
                                }
                                else {
                                    const auto r = api.execute(
                                        "reset_config",
                                        nlohmann::json::parse(request.body()));
                                    result = {
                                        {"success", r.has_value()},
                                        {"message", r ? r->message : r.error()},
                                        {"data", r ? r->data
                                                   : nlohmann::json::object()}};
                                    if (!r) {
                                        response.result(
                                            http::status::bad_request);
                                    }
                                }
                            }
                            else {
                                response.result(http::status::not_found);
                                result = {{"success", false},
                                          {"message", "not found"}};
                            }
                        }
                        catch (const HostServiceError &e) {
                            response.result(
                                http::status::internal_server_error);
                            result = {{"error",
                                       {{"message", e.what()},
                                        {"type", "server_error"}}}};
                        }
                        catch (const std::exception &e) {
                            response.result(http::status::bad_request);
                            result = {{"success", false},
                                      {"message", e.what()}};
                        }
                        if (options.allowedOrigin &&
                            std::string(request[http::field::origin]) ==
                                *options.allowedOrigin &&
                            response.result() != http::status::forbidden)
                        {
                            response.set(
                                http::field::access_control_allow_origin,
                                *options.allowedOrigin);
                            response.set(http::field::vary, "Origin");
                        }
                        if (!binaryResponse) {
                            response.body() = result.dump();
                        }
                        response.prepare_payload();
                        stream.expires_after(std::chrono::seconds(5));
                        http::write(stream, response);
                        beast::error_code ec;
                        stream.socket().shutdown(tcp::socket::shutdown_both,
                                                 ec);
                    }
                    catch (const IdleSocketClose &) {
                    }
                    catch (const std::exception &e) {
                        spdlog::error("request failed: {}", e.what());
                    }
                    requestSlots.release();
                    finished->store(true);
                },
                std::move(socket));
            workers.push_back({std::move(worker), std::move(finished)});
        }
        beast::error_code ignored;
        acceptor.close(ignored);
        if (systemTray) {
            systemTray->stop();
        }
        stopStreamWorker();
        if (hotkey) {
            hotkey->stop();
        }
        if (voiceOverlay) {
            voiceOverlay->hide();
        }
        if (revisionHotkey) {
            revisionHotkey->stop();
        }
        if (screenshotHotkey) {
            screenshotHotkey->stop();
        }
        if (screenshotOverlay) {
            screenshotOverlay->cancel();
            screenshotOverlay.reset();
        }
        {
            std::shared_ptr<zenny::core::ScreenRecorder> recorder;
            {
                std::lock_guard lock(screenRecordingMutex);
                recorder = screenRecorder;
            }
            if (recorder) {
                recorder->stop();
                recorder->join();
            }
            {
                std::lock_guard lock(screenRecordingMutex);
                screenRecorder.reset();
            }
        }
        if (recordingOverlay) {
            recordingOverlay->hide();
            recordingOverlay.reset();
        }
        for (auto &worker : workers) {
            worker.thread.join();
        }
        if (asrWarmupThread.joinable()) {
            asrWarmupThread.join();
        }
        if (recording.recording()) {
            (void)recording.stop();
        }
        releaseRecording();
        if (hostStreamActive && options.streamingRecognizer) {
            options.streamingRecognizer->cancel();
        }
        spdlog::info("ZenVox stopped");
        return 0;
    }
    catch (const std::exception &e) {
        spdlog::error("{}", e.what());
        return 1;
    }
}

zenny::core::ServiceRuntime::~ServiceRuntime()
{
    stop();
}

std::expected<void, std::string>
zenny::core::ServiceRuntime::start(ServiceOptions options)
{
    if (m_running) {
        return std::unexpected("service is already running");
    }
    if (m_thread.joinable()) {
        m_thread.join();
    }
    m_stop = false;
    m_cancel = std::stop_source{};
    options.cancellation = m_cancel.get_token();
    m_running = true;
    auto startup = std::make_shared<std::promise<bool>>();
    auto ready = startup->get_future();
    const auto onListening = std::move(options.onListening);
    auto listening = std::make_shared<std::atomic_bool>(false);
    options.onListening = [startup, listening,
                           onListening](unsigned short port) {
        if (onListening) {
            onListening(port);
        }
        listening->store(true);
        startup->set_value(true);
    };
    try {
        m_thread = std::thread(
            [this, options = std::move(options), startup, listening] {
                try {
                    runService(options, [this] { return m_stop.load(); });
                }
                catch (...) {
                }
                if (!listening->load()) {
                    startup->set_value(false);
                }
                m_running = false;
            });
    }
    catch (const std::exception &error) {
        m_running = false;
        return std::unexpected(error.what());
    }
    if (!ready.get()) {
        m_thread.join();
        return std::unexpected("service failed to start");
    }
    return {};
}

void zenny::core::ServiceRuntime::stop()
{
    m_stop = true;
    m_cancel.request_stop();
    if (m_thread.joinable()) {
        m_thread.join();
    }
    m_running = false;
}

bool zenny::core::ServiceRuntime::running() const
{
    return m_running;
}
