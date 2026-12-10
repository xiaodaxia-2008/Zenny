#include "api_recognition_bridge.h"
#include "../core/audio_decode.h"
#include "../core/ffmpeg_decode.h"
#include "app_config.h"
#include "voice_pipeline_controller.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QImageReader>
#include <QMetaObject>
#include <chrono>
#include <condition_variable>
#include <mutex>

namespace zenny
{
namespace
{
enum class StreamOperation
{
    Start,
    Accept,
    Finish,
    ReserveRecording
};

void releaseGuiRecording()
{
    if (auto *app = QCoreApplication::instance()) {
        QMetaObject::invokeMethod(
            app,
            [] {
                if (auto *controller = VoicePipelineController::instance()) {
                    controller->releaseApiRecording();
                }
            },
            Qt::QueuedConnection);
    }
}

void cancelGuiStream()
{
    if (auto *app = QCoreApplication::instance()) {
        QMetaObject::invokeMethod(
            app,
            [] {
                if (auto *controller = VoicePipelineController::instance()) {
                    controller->cancelApiStream();
                }
            },
            Qt::QueuedConnection);
    }
}

std::expected<std::string, std::string>
dispatchStream(StreamOperation operation, QByteArray data,
               std::stop_token token)
{
    if (token.stop_requested()) {
        return std::unexpected("streaming cancelled");
    }

    struct State
    {
        std::mutex mutex;
        std::condition_variable_any condition;
        bool done = false;
        std::expected<std::string, std::string> result =
            std::unexpected("request did not complete");
    };

    auto state = std::make_shared<State>();
    auto *app = QCoreApplication::instance();
    if (!app ||
        !QMetaObject::invokeMethod(
            app,
            [state, operation, data = std::move(data)] {
                {
                    std::lock_guard lock(state->mutex);
                    if (state->done) {
                        return;
                    }
                }
                const auto complete = [state](std::expected<QString, QString>
                                                  result) {
                    {
                        std::lock_guard lock(state->mutex);
                        if (state->done) {
                            return;
                        }
                        state->result =
                            result ? std::expected<std::string, std::string>(
                                         result->toUtf8().toStdString())
                                   : std::unexpected(
                                         result.error().toUtf8().toStdString());
                        state->done = true;
                    }
                    state->condition.notify_all();
                };
                auto *controller = VoicePipelineController::instance();
                if (!controller) {
                    complete(std::unexpected(
                        QStringLiteral("Voice input controller unavailable.")));
                }
                else if (operation == StreamOperation::Start) {
                    controller->startApiStream(complete);
                }
                else if (operation == StreamOperation::Accept) {
                    controller->acceptApiStream(data, complete);
                }
                else if (operation == StreamOperation::Finish) {
                    controller->finishApiStream(complete);
                }
                else {
                    const auto reserved = controller->reserveApiRecording();
                    if (reserved) {
                        complete(QString{});
                    }
                    else {
                        complete(std::unexpected(reserved.error()));
                    }
                }
            },
            Qt::QueuedConnection))
    {
        return std::unexpected("cannot dispatch streaming recognition");
    }
    std::unique_lock lock(state->mutex);
    if (!state->condition.wait_for(lock, token, std::chrono::minutes(5),
                                   [&] { return state->done; }))
    {
        state->done = true;
        lock.unlock();
        if (operation == StreamOperation::ReserveRecording) {
            releaseGuiRecording();
        }
        else {
            cancelGuiStream();
        }
        return std::unexpected(token.stop_requested() ? "streaming cancelled"
                                                      : "streaming timed out");
    }
    return std::move(state->result);
}
} // namespace

core::ServiceRecordingReservation makeGuiRecordingReservation()
{
    return {[](std::stop_token token) -> std::expected<void, std::string> {
                auto result = dispatchStream(StreamOperation::ReserveRecording,
                                             {}, token);
                if (!result) {
                    return std::unexpected(result.error());
                }
                return {};
            },
            releaseGuiRecording};
}

core::ServiceStreamingRecognizer makeGuiStreamingRecognizer()
{
    return {[](std::stop_token token) -> std::expected<void, std::string> {
                auto result = dispatchStream(StreamOperation::Start, {}, token);
                if (!result) {
                    return std::unexpected(result.error());
                }
                return {};
            },
            [](std::span<const std::uint8_t> pcm, std::stop_token token) {
                return dispatchStream(
                    StreamOperation::Accept,
                    QByteArray(reinterpret_cast<const char *>(pcm.data()),
                               static_cast<qsizetype>(pcm.size())),
                    token);
            },
            [](std::stop_token token) {
                return dispatchStream(StreamOperation::Finish, {}, token);
            },
            cancelGuiStream};
}

std::expected<core::ServiceTranscription, std::string>
transcribeWithGuiRecognizer(std::span<const std::uint8_t> audio,
                            std::stop_token cancellation)
{
    if (cancellation.stop_requested()) {
        return std::unexpected("transcription cancelled");
    }
    const auto decoded = core::decodeRecognitionAudio(audio);
    if (!decoded) {
        return std::unexpected(decoded.error());
    }
    const auto pcm = core::pcm16LittleEndian(decoded->samples);
    const QByteArray bytes(reinterpret_cast<const char *>(pcm.data()),
                           static_cast<qsizetype>(pcm.size()));

    struct State
    {
        std::mutex mutex;
        std::condition_variable_any condition;
        bool done = false;
        std::expected<core::ServiceTranscription, std::string> result =
            std::unexpected("request did not complete");
    };

    const auto state = std::make_shared<State>();
    auto *app = QCoreApplication::instance();
    if (!app) {
        return std::unexpected("application unavailable");
    }
    const bool queued = QMetaObject::invokeMethod(
        app,
        [state, bytes, rate = decoded->sampleRate,
         channels = decoded->channels] {
            {
                std::lock_guard lock(state->mutex);
                if (state->done) {
                    return;
                }
            }
            auto complete =
                [state](std::expected<core::ServiceTranscription, std::string>
                            result) {
                    {
                        std::lock_guard lock(state->mutex);
                        if (state->done) {
                            return;
                        }
                        state->result = std::move(result);
                        state->done = true;
                    }
                    state->condition.notify_all();
                };
            auto *controller = VoicePipelineController::instance();
            if (!controller) {
                complete(
                    std::unexpected("Voice input controller unavailable."));
                return;
            }
            const auto &config = appConfig();
            const auto preset =
                config.asrPresets.find(config.settings.asrProviderId);
            const auto language = preset == config.asrPresets.end()
                                      ? std::string{}
                                      : preset->second.languages;
            controller->submitApiTranscription(
                bytes, rate, channels,
                [complete, language](const ApiTranscriptionResult &result) {
                    if (!result.error.isEmpty()) {
                        complete(std::unexpected(
                            result.error.toUtf8().toStdString()));
                        return;
                    }
                    complete(core::ServiceTranscription{
                        result.text.toUtf8().toStdString(), result.duration,
                        language});
                });
        },
        Qt::QueuedConnection);
    if (!queued) {
        return std::unexpected("cannot dispatch transcription");
    }
    std::unique_lock lock(state->mutex);
    if (!state->condition.wait_for(lock, cancellation, std::chrono::minutes(5),
                                   [&] { return state->done; }))
    {
        state->done = true;
        return std::unexpected(cancellation.stop_requested()
                                   ? "transcription cancelled"
                                   : "transcription timed out");
    }
    return std::move(state->result);
}

std::expected<core::PpOcrResult, std::string>
recognizeWithGuiRecognizer(std::span<const std::uint8_t> encoded,
                           std::stop_token cancellation)
{
    if (cancellation.stop_requested()) {
        return std::unexpected("OCR cancelled");
    }
    constexpr qint64 maxPixels = 100000000;
    QByteArray data(reinterpret_cast<const char *>(encoded.data()),
                    static_cast<qsizetype>(encoded.size()));
    QBuffer buffer(&data);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    const auto size = reader.size();
    if (size.isValid() &&
        static_cast<qint64>(size.width()) * size.height() > maxPixels)
    {
        return std::unexpected("Invalid or oversized image file");
    }
    const auto image = reader.read();
    if (image.isNull() ||
        static_cast<qint64>(image.width()) * image.height() > maxPixels)
    {
        return std::unexpected("Invalid or oversized image file");
    }
    return recognizeWithGuiRecognizer(image, cancellation);
}

std::expected<core::PpOcrResult, std::string>
recognizeWithGuiRecognizer(const QImage &image, std::stop_token cancellation)
{
    if (cancellation.stop_requested()) {
        return std::unexpected("OCR cancelled");
    }

    struct State
    {
        std::mutex mutex;
        std::condition_variable_any condition;
        bool done = false;
        std::expected<core::PpOcrResult, std::string> result =
            std::unexpected("request did not complete");
    };

    const auto state = std::make_shared<State>();
    auto *app = QCoreApplication::instance();
    if (!app) {
        return std::unexpected("application unavailable");
    }
    const bool queued = QMetaObject::invokeMethod(
        app,
        [state, image] {
            {
                std::lock_guard lock(state->mutex);
                if (state->done) {
                    return;
                }
            }
            const auto complete =
                [state](std::expected<core::PpOcrResult, std::string> result) {
                    {
                        std::lock_guard lock(state->mutex);
                        if (state->done) {
                            return;
                        }
                        state->result = std::move(result);
                        state->done = true;
                    }
                    state->condition.notify_all();
                };
            auto *controller = VoicePipelineController::instance();
            if (!controller) {
                complete(
                    std::unexpected("Voice input controller unavailable."));
                return;
            }
            controller->submitDetailedOcr(
                image, [complete, width = image.width(),
                        height = image.height()](const ApiOcrResult &result) {
                    if (!result.error.isEmpty()) {
                        complete(std::unexpected(
                            result.error.toUtf8().toStdString()));
                        return;
                    }
                    core::PpOcrResult recognized;
                    recognized.text = result.text.toUtf8().toStdString();
                    recognized.width = width;
                    recognized.height = height;
                    for (const auto &block : result.blocks) {
                        recognized.regions.push_back(
                            {block.text.toUtf8().toStdString(),
                             static_cast<float>(block.bounds.x()),
                             static_cast<float>(block.bounds.y()),
                             static_cast<float>(block.bounds.width()),
                             static_cast<float>(block.bounds.height())});
                    }
                    complete(std::move(recognized));
                });
        },
        Qt::QueuedConnection);
    if (!queued) {
        return std::unexpected("cannot dispatch OCR");
    }
    std::unique_lock lock(state->mutex);
    if (!state->condition.wait_for(lock, cancellation, std::chrono::minutes(2),
                                   [&] { return state->done; }))
    {
        state->done = true;
        return std::unexpected(cancellation.stop_requested() ? "OCR cancelled"
                                                             : "OCR timed out");
    }
    return std::move(state->result);
}
} // namespace zenny
