#pragma once

#include "../core/asr_service.h"
#include "speech_recognizer.h"

namespace zenny::core
{
class AsrSession;
}

namespace zenny
{
class CoreOfflineSpeechRecognizer final : public SpeechRecognizer
{
public:
    CoreOfflineSpeechRecognizer(core::AsrConfig config,
                                QObject *parent = nullptr);
    ~CoreOfflineSpeechRecognizer() override;
    std::expected<void, QString> start() override;
    void stop() override;
    bool isRunning() const override;
    bool isStreaming() const override;
    void acceptPcm16(const QByteArray &audioData, int sampleRate,
                     int channelCount) override;
    void finish() override;
    void resetStream() override;

private:
    core::AsrConfig m_config;
    std::unique_ptr<core::AsrSession> m_session;
    QString m_lastText;
    bool m_failed = false;
};
} // namespace zenny
