#include "tts_audio.h"
#include "../../core/audio_decode.h"
#include "../../core/ffmpeg_decode.h"
#include "../../core/wav_encoder.h"
#include <QString>

namespace zenny
{

QByteArray resampleFloatToInt16(const float *samples, qsizetype n,
                                int inputRate, int outputRate)
{
    if (!samples || n <= 0) {
        return {};
    }
    const auto pcm = core::resampleFloatToPcm16(
        {samples, static_cast<std::size_t>(n)}, inputRate, outputRate);
    return QByteArray(reinterpret_cast<const char *>(pcm.data()),
                      static_cast<qsizetype>(pcm.size()));
}

QByteArray pcm16ToWav(const QByteArray &pcm16, int sampleRate)
{
    const auto *bytes =
        reinterpret_cast<const std::uint8_t *>(pcm16.constData());
    const auto encoded = core::encodePcm16Wav(
        {bytes, static_cast<std::size_t>(pcm16.size())}, sampleRate, 1);
    return encoded ? QByteArray(reinterpret_cast<const char *>(encoded->data()),
                                static_cast<qsizetype>(encoded->size()))
                   : QByteArray{};
}

QByteArray pcm16ToMp3(const QByteArray &pcm16, int sampleRate, QString *error)
{
    const auto encoded = core::encodeAudio(
        {reinterpret_cast<const std::uint8_t *>(pcm16.constData()),
         static_cast<std::size_t>(pcm16.size())},
        sampleRate, 1, core::AudioExportFormat::Mp3);
    if (!encoded) {
        *error = QString::fromStdString(encoded.error());
        return {};
    }
    return QByteArray(reinterpret_cast<const char *>(encoded->data()),
                      static_cast<qsizetype>(encoded->size()));
}

} // namespace zenny
