#pragma once

#include "application_api.h"
#include "ocr_service.h"
#include "video_editor.h"
#include "voice_overlay.h"
#include <atomic>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace zenny::core
{
class ConfigStore;
class AudioCapture;
class ScreenshotOverlay;
class RecordingOverlay;

struct ServiceTranscription
{
    std::string text;
    double duration = 0;
    std::string language;
};

struct ServiceStreamingRecognizer
{
    std::function<std::expected<void, std::string>(std::stop_token)> start;
    std::function<std::expected<std::string, std::string>(
        std::span<const std::uint8_t>, std::stop_token)>
        accept;
    std::function<std::expected<std::string, std::string>(std::stop_token)>
        finish;
    std::function<void()> cancel;
};

struct ServiceRecordingReservation
{
    std::function<std::expected<void, std::string>(std::stop_token)> acquire;
    std::function<void()> release;
};

struct ServiceSubtitleContext
{
    std::mutex mutex;
    using CancelFn = std::function<bool()>;
    using ProgressFn = std::function<void(int done, int total)>;
    std::function<std::expected<std::vector<SubtitleCue>, std::string>(
        const std::filesystem::path &, const CancelFn &, const ProgressFn &)>
        generate;
};

struct ServiceChatVoiceContext
{
    std::mutex mutex;
    std::function<std::expected<void, std::string>()> start;
    std::function<std::expected<std::string, std::string>()> stop;
};

struct ServiceOptions
{
    std::filesystem::path root = std::filesystem::current_path();
    std::optional<std::filesystem::path> modelsDir;
    // Used when a model is absent from modelsDir, for host-downloaded models.
    std::optional<std::filesystem::path> fallbackModelsDir;
    std::optional<std::filesystem::path> configFile;
    std::optional<std::filesystem::path> historyFile;
    std::string listenAddress = "127.0.0.1";
    std::optional<std::string> allowedOrigin;
    unsigned short port = 8767;
    bool noHotkey = false;
    bool disableSystemTray = false;
    // A host can provide its own capture device; the default uses miniaudio.
    std::function<std::unique_ptr<AudioCapture>()> createAudioCapture;
    // A host can provide its own voice overlay; the default uses the native
    // platform overlay.
    std::function<std::unique_ptr<VoiceOverlay>()> createVoiceOverlay;
    // A host with its own UI loop (the Raven GUI) supplies its overlay
    // implementations; without them, overlays are disabled.
    std::function<std::unique_ptr<ScreenshotOverlay>()> createScreenshotOverlay;
    std::function<std::unique_ptr<RecordingOverlay>()> createRecordingOverlay;
    std::function<std::expected<void, std::string>(std::string_view)>
        insertText;
    // Called for hotkey recognition when copyToClipboard is enabled, before
    // text insertion is attempted. Hosts that own a UI toolkit should marshal
    // this callback to its UI thread.
    std::function<void(std::string)> copyTextToClipboard;
    std::optional<ServiceRecordingReservation> recordingReservation;
    std::string version;
    std::function<void(unsigned short)> onListening;
    // Called on a request worker after a configuration update is persisted.
    std::function<void()> onConfigChanged;
    // Invoked after the screenshot overlay asks AI about a selected area.
    // The PNG is provided as base64; hosts marshal it to their UI thread.
    std::function<void(std::string)> onScreenshotAskAi;
    // Hosts may serialize changes with their own live configuration state.
    std::function<ApiResult(const nlohmann::json &, std::stop_token)>
        applyConfigPatch;
    std::function<ApiResult(std::stop_token)> resetConfig;
    // Called on the recognition worker after a nonempty result is saved.
    std::function<void(const std::string &)> onTranscription;
    // Runs on a request worker; return promptly when cancellation is requested.
    std::function<std::expected<ServiceTranscription, std::string>(
        std::span<const std::uint8_t>, std::stop_token)>
        transcribeAudio;
    std::optional<ServiceStreamingRecognizer> streamingRecognizer;
    std::stop_token cancellation;
    // Runs on a request worker; return promptly when cancellation is requested.
    std::function<std::expected<PpOcrResult, std::string>(
        std::span<const std::uint8_t>, std::stop_token)>
        recognizeImage;
    // When supplied, the host owns and has already loaded this shared store.
    std::shared_ptr<ConfigStore> configStore;
    // Optional host callback returning active UI language ("zh-CN", "en", ...).
    std::function<std::string()> resolveLanguage;
    // Called when a screen recording finishes so a host can open its editor.
    std::function<void(std::filesystem::path)> onRecordingFinished;
    // Shared context used by the GUI editor to request subtitle transcription.
    std::shared_ptr<ServiceSubtitleContext> subtitleContext;
    // Shared context used by the GUI chat page for voice input.
    std::shared_ptr<ServiceChatVoiceContext> chatVoiceContext;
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
    std::stop_source m_cancel;
    std::thread m_thread;
};
} // namespace zenny::core
