#include "local_ai_api_server.h"

#include "../core/service_runtime.h"
#include "api_recognition_bridge.h"
#include "app_config.h"
#include "application_service.h"
#include "utils.h"

#include <QCoreApplication>
#include <QDir>
#include <QHostAddress>
#include <QMetaObject>
#include <QPointer>
#include <algorithm>
#include <condition_variable>
#include <filesystem>
#include <mutex>

namespace zenny
{
namespace
{
LocalAiApiServer *s_instance = nullptr;

std::filesystem::path pathFromQString(const QString &path)
{
    return std::filesystem::u8path(path.toUtf8().constData());
}

core::ApiResult dispatchConfig(const std::string &operation,
                               const nlohmann::json &arguments,
                               std::stop_token cancellation,
                               QPointer<LocalAiApiServer> server)
{
    if (cancellation.stop_requested()) {
        return std::unexpected("configuration request cancelled");
    }

    struct State
    {
        std::mutex mutex;
        std::condition_variable_any condition;
        bool done = false;
        core::ApiResult result = std::unexpected("request did not complete");
    };

    auto state = std::make_shared<State>();
    auto *app = QCoreApplication::instance();
    if (!app ||
        !QMetaObject::invokeMethod(
            app,
            [state, operation, arguments, server] {
                {
                    std::lock_guard lock(state->mutex);
                    if (state->done) {
                        return;
                    }
                }
                auto result = ApplicationService::instance().executeTool(
                    operation, arguments);
                if (result && !saveAppConfig()) {
                    result = std::unexpected("Failed to save configuration");
                }
                if (result && server) {
                    emit server->configurationChanged();
                }
                {
                    std::lock_guard lock(state->mutex);
                    if (state->done) {
                        return;
                    }
                    state->result = std::move(result);
                    state->done = true;
                }
                state->condition.notify_all();
                if (result && operation == "reset_config" && server) {
                    QMetaObject::invokeMethod(server,
                                              &LocalAiApiServer::applySettings,
                                              Qt::QueuedConnection);
                }
            },
            Qt::QueuedConnection))
    {
        return std::unexpected("cannot dispatch configuration request");
    }
    std::unique_lock lock(state->mutex);
    if (!state->condition.wait(lock, cancellation, [&] { return state->done; }))
    {
        state->done = true;
        return std::unexpected("configuration request cancelled");
    }
    return std::move(state->result);
}
} // namespace

LocalAiApiServer::LocalAiApiServer(QObject *parent)
    : QObject(parent), m_runtime(std::make_unique<core::ServiceRuntime>())
{
    s_instance = this;
}

LocalAiApiServer::~LocalAiApiServer()
{
    shutdown();
    if (s_instance == this) {
        s_instance = nullptr;
    }
}

LocalAiApiServer *LocalAiApiServer::instance()
{
    return s_instance;
}

void LocalAiApiServer::applySettings()
{
    const auto &settings = appConfig().settings;
    const bool enabled = settings.apiServerEnabled;
    const QString host =
        QString::fromStdString(settings.apiServerHost).trimmed();
    const auto port =
        static_cast<quint16>(std::clamp(settings.apiServerPort, 0, 65535));
    if (m_runtime->running() && enabled && host == m_host && port == m_port) {
        saveAppConfig();
        return;
    }
    shutdown();
    m_host = host;
    m_port = port;
    if (!enabled) {
        return;
    }
    QHostAddress address;
    if (!host.isEmpty() && (!address.setAddress(host) || !address.isLoopback()))
    {
        emit errorOccurred(
            QStringLiteral("API server host must be a loopback IP address."));
        return;
    }
    if (!saveAppConfig()) {
        emit errorOccurred(QStringLiteral("Failed to save configuration"));
        return;
    }
    core::ServiceOptions options;
    options.configStore = sharedAppConfigStore();
    options.configFile = pathFromQString(appConfigPath());
    options.root = pathFromQString(QCoreApplication::applicationDirPath());
    options.modelsDir = options.root / "models";
    options.fallbackModelsDir =
        pathFromQString(QDir(appDataDir()).filePath("models"));
    options.listenAddress = host.isEmpty() ? "127.0.0.1" : host.toStdString();
    options.port = port;
    options.noHotkey = true;
    options.version = QCoreApplication::applicationVersion().toStdString();
    options.transcribeAudio = transcribeWithGuiRecognizer;
    options.streamingRecognizer = makeGuiStreamingRecognizer();
    options.recordingReservation = makeGuiRecordingReservation();
    options.recognizeImage = [](std::span<const std::uint8_t> image,
                                std::stop_token cancellation) {
        return recognizeWithGuiRecognizer(image, cancellation);
    };
    QPointer<LocalAiApiServer> guard(this);
    options.applyConfigPatch = [guard](const nlohmann::json &patch,
                                       std::stop_token token) {
        return dispatchConfig("update_config", patch, token, guard);
    };
    options.resetConfig = [guard](std::stop_token token) {
        return dispatchConfig("reset_config", {{"confirmed", true}}, token,
                              guard);
    };
    options.onTranscription = [guard](const std::string &text) {
        if (auto *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [guard, text] {
                    if (guard) {
                        emit guard->transcriptionCompleted(
                            QString::fromUtf8(text));
                    }
                },
                Qt::QueuedConnection);
        }
    };
    options.onListening = [guard](unsigned short actualPort) {
        if (auto *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [guard, actualPort] {
                    if (guard) {
                        emit guard->listeningChanged(true);
                        emit guard->serverStarted(actualPort);
                    }
                },
                Qt::QueuedConnection);
        }
    };
    if (auto result = m_runtime->start(std::move(options)); !result) {
        emit errorOccurred(QString::fromStdString(result.error()));
    }
}

void LocalAiApiServer::shutdown()
{
    if (m_runtime && m_runtime->running()) {
        m_runtime->stop();
        emit listeningChanged(false);
    }
}
} // namespace zenny
