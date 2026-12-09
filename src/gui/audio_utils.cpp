#include "audio_utils.h"
#include "../core/audio_decode.h"
#include "../core/ffmpeg_decode.h"
#include "../core/wav_decoder.h"
#include "../core/wav_encoder.h"
#include "logging.h"

#include <QBuffer>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>

namespace zenny
{

std::expected<DecodedAudioFile, QString>
decodeAudioDeviceToPcm16(QIODevice *device, int timeoutMs)
{
    if (!device || !device->isOpen() || !device->isReadable()) {
        return std::unexpected(
            QStringLiteral("Audio input device is not open for reading."));
    }

    const auto bytes = device->readAll();
    if (bytes.isEmpty()) {
        return std::unexpected(
            QStringLiteral("Audio data is empty or unreadable."));
    }
    const auto decoded = core::decodeAudioFile(
        {reinterpret_cast<const std::uint8_t *>(bytes.constData()),
         static_cast<std::size_t>(bytes.size())},
        std::chrono::milliseconds(timeoutMs));
    if (!decoded) {
        return std::unexpected(QString::fromStdString(decoded.error()));
    }
    const auto pcm = core::pcm16LittleEndian(decoded->samples);
    return DecodedAudioFile{
        QByteArray(reinterpret_cast<const char *>(pcm.data()),
                   static_cast<qsizetype>(pcm.size())),
        decoded->sampleRate, decoded->channels};
}

std::expected<DecodedAudioFile, QString>
decodeAudioDataToPcm16(const QByteArray &data, int timeoutMs)
{
    if (data.isEmpty()) {
        return std::unexpected(QStringLiteral("Audio data is empty."));
    }

    QBuffer buffer;
    buffer.setData(data);
    if (!buffer.open(QIODevice::ReadOnly)) {
        return std::unexpected(QStringLiteral("Failed to open audio data."));
    }

    return decodeAudioDeviceToPcm16(&buffer, timeoutMs);
}

std::expected<DecodedAudioFile, QString>
decodeAudioFileToPcm16(const QString &path, int timeoutMs)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return std::unexpected(QStringLiteral("Failed to open audio file: %1")
                                   .arg(file.errorString()));
    }

    return decodeAudioDeviceToPcm16(&file, timeoutMs);
}

bool savePcm16ToWav(const QByteArray &pcm16, int sampleRate, int channels,
                    const QString &filePath)
{
    const auto *bytes =
        reinterpret_cast<const std::uint8_t *>(pcm16.constData());
    const auto wav = core::encodePcm16Wav(
        {bytes, static_cast<std::size_t>(pcm16.size())}, sampleRate, channels);
    if (!wav) {
        SPDLOG_WARN("Failed to encode WAV: {}", wav.error());
        return false;
    }

    QFile file(filePath);
    if (!file.open(QIODevice::WriteOnly)) {
        SPDLOG_WARN("Failed to write WAV: {}", filePath);
        return false;
    }

    if (file.write(reinterpret_cast<const char *>(wav->data()), wav->size()) !=
            static_cast<qint64>(wav->size()) ||
        !file.flush())
    {
        SPDLOG_WARN("Failed to write WAV: {}", filePath);
        return false;
    }

    SPDLOG_INFO("WAV saved: {}", filePath);
    return true;
}

bool savePcm16ToM4a(const QByteArray &pcm16, int sampleRate, int channels,
                    const QString &filePath)
{
    const auto encoded = core::encodeAudio(
        {reinterpret_cast<const std::uint8_t *>(pcm16.constData()),
         static_cast<std::size_t>(pcm16.size())},
        sampleRate, channels, core::AudioExportFormat::M4a);
    if (!encoded) {
        SPDLOG_WARN("Failed to encode M4A: {}", encoded.error());
        return false;
    }
    QFile file(filePath);
    if (!file.open(QIODevice::WriteOnly) ||
        file.write(reinterpret_cast<const char *>(encoded->data()),
                   static_cast<qint64>(encoded->size())) !=
            static_cast<qint64>(encoded->size()) ||
        !file.flush())
    {
        SPDLOG_WARN("Failed to save M4A: {}", filePath);
        return false;
    }
    return true;
}

} // namespace zenny
