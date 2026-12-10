#pragma once

#include <QObject>
#include <QString>

#include <memory>

namespace zenny
{
namespace core
{
class ServiceRuntime;
}

/// Exposes the local AI services through an OpenAI-compatible HTTP API:
///
///   POST /v1/audio/transcriptions  (multipart/form-data: file, model)
///   POST /v1/ocr                    (multipart/form-data: file)
///   POST /v1/images/ocr             (alias for /v1/ocr)
///   POST /v1/audio/speech          (JSON: input, voice, speed,
///                                   response_format; returns audio)
///   GET  /v1/models
///   GET  /health
///
/// The server runs on its own worker thread. Transcription and OCR requests
/// are delegated to the shared recognizers owned by VoicePipelineController,
/// while TTS requests use the configured backend. No second ASR/OCR model copy
/// is loaded. Requests are rejected while a microphone session is running.
/// TTS backends ("edge" = Microsoft Edge online, "melo" = offline MeloTTS)
/// return 24 kHz 16-bit mono PCM.
class LocalAiApiServer final : public QObject
{
    Q_OBJECT

public:
    explicit LocalAiApiServer(QObject *parent = nullptr);
    ~LocalAiApiServer() override;

    static LocalAiApiServer *instance();

public slots:
    /// (Re)applies host/port/enabled/api-key from appConfig().settings.
    void applySettings();

    /// Stops listening and tears down the worker thread.
    void shutdown();

signals:
    void listeningChanged(bool listening);
    void serverStarted(quint16 port);
    void errorOccurred(const QString &message);
    void transcriptionCompleted(const QString &text);
    void configurationChanged();

private:
    std::unique_ptr<core::ServiceRuntime> m_runtime;
    QString m_host;
    quint16 m_port = 0;
};

} // namespace zenny
