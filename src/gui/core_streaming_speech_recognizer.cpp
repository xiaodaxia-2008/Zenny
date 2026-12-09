#include "core_streaming_speech_recognizer.h"
#include "logging.h"
#include "../core/asr_session.h"


namespace zenny
{
CoreStreamingSpeechRecognizer::CoreStreamingSpeechRecognizer(
    core::AsrConfig config, QObject *parent)
    : SpeechRecognizer(parent), m_config(std::move(config))
{
}

CoreStreamingSpeechRecognizer::~CoreStreamingSpeechRecognizer() = default;

std::expected<void, QString> CoreStreamingSpeechRecognizer::start()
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

void CoreStreamingSpeechRecognizer::stop()
{
    m_session.reset();
    m_lastText.clear();
    m_failed = false;
}

bool CoreStreamingSpeechRecognizer::isRunning() const
{
    return bool(m_session);
}

bool CoreStreamingSpeechRecognizer::isStreaming() const
{
    return true;
}

void CoreStreamingSpeechRecognizer::acceptPcm16(const QByteArray &data,
                                                int rate, int channels)
{
    if (!m_session || data.isEmpty() || m_failed) {
        return;
    }
    try {
        const auto text = QString::fromUtf8(m_session->accept(
            {reinterpret_cast<const std::uint8_t *>(data.constData()),
             static_cast<std::size_t>(data.size())}, rate, channels));
        if (!text.isEmpty() && text != m_lastText) {
            m_lastText = text;
            emit resultChanged(text, false);
        }
    }
    catch (const std::exception &error) {
        m_failed = true;
        SPDLOG_ERROR("Streaming ASR failed: {}", error.what());
    }
}

void CoreStreamingSpeechRecognizer::finish()
{
    QString text;
    try {
        if (m_session && !m_failed && m_session->streaming()) {
            text = QString::fromUtf8(m_session->finish());
        }
    }
    catch (const std::exception &error) {
        SPDLOG_ERROR("Streaming ASR failed: {}", error.what());
    }
    emit resultChanged(text, true);
}

void CoreStreamingSpeechRecognizer::resetStream()
{
    m_lastText.clear();
    m_failed = false;
    if (!m_session) {
        return;
    }
    try {
        m_session->reset();
    }
    catch (const std::exception &error) {
        m_failed = true;
        SPDLOG_ERROR("Failed to reset streaming ASR: {}", error.what());
    }
}
} // namespace zenny
