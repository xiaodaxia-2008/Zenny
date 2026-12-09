#include "core_offline_speech_recognizer.h"
#include "../core/asr_session.h"
#include "logging.h"


namespace zenny
{
CoreOfflineSpeechRecognizer::CoreOfflineSpeechRecognizer(core::AsrConfig config,
                                                         QObject *parent)
    : SpeechRecognizer(parent), m_config(std::move(config))
{
}

CoreOfflineSpeechRecognizer::~CoreOfflineSpeechRecognizer() = default;

std::expected<void, QString> CoreOfflineSpeechRecognizer::start()
{
    if (m_session) {
        return {};
    }
    try {
        m_session = std::make_unique<core::AsrSession>(m_config, std::nullopt);
        return {};
    }
    catch (const std::exception &error) {
        return std::unexpected(QString::fromUtf8(error.what()));
    }
}

void CoreOfflineSpeechRecognizer::stop()
{
    m_session.reset();
    m_lastText.clear();
    m_failed = false;
}

bool CoreOfflineSpeechRecognizer::isRunning() const
{
    return bool(m_session);
}

bool CoreOfflineSpeechRecognizer::isStreaming() const
{
    return false;
}

void CoreOfflineSpeechRecognizer::acceptPcm16(const QByteArray &audioData,
                                              int sampleRate, int channelCount)
{
    if (!m_session || audioData.isEmpty() || m_failed) {
        return;
    }
    try {
        const QString text = QString::fromUtf8(m_session->accept(
            {reinterpret_cast<const std::uint8_t *>(audioData.constData()),
             static_cast<std::size_t>(audioData.size())}, sampleRate, channelCount));
        if (!text.isEmpty() && text != m_lastText) {
            m_lastText = text;
            emit resultChanged(text, false);
        }
    }
    catch (const std::exception &error) {
        m_failed = true;
        SPDLOG_ERROR("Offline ASR failed: {}", error.what());
    }
}

void CoreOfflineSpeechRecognizer::finish()
{
    QString text;
    try {
        if (m_session && !m_failed) {
            text = QString::fromUtf8(m_session->finish());
        }
    }
    catch (const std::exception &error) {
        SPDLOG_ERROR("Offline ASR failed: {}", error.what());
    }
    resetStream();
    emit resultChanged(text, true);
}

void CoreOfflineSpeechRecognizer::resetStream()
{
    if (m_session) {
        m_session->reset();
    }
    m_lastText.clear();
    m_failed = false;
}
} // namespace zenny
