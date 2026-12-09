#pragma once
#include "../core/audio_segmentation.h"

#include <QByteArray>
#include <QString>

#include <expected>
#include <span>
#include <vector>

class QIODevice;

namespace zenny
{

struct DecodedAudioFile
{
    QByteArray pcm16;
    int sampleRate = 0;
    int channels = 0;
};

/// Decode audio from an already-open readable device. The device remains
/// owned by the caller and must stay alive until this function returns.
std::expected<DecodedAudioFile, QString>
decodeAudioDeviceToPcm16(QIODevice *device, int timeoutMs = 30000);

/// Decode audio bytes; FFmpeg may use temporary files for unsupported formats.
std::expected<DecodedAudioFile, QString>
decodeAudioDataToPcm16(const QByteArray &data, int timeoutMs = 30000);

std::expected<DecodedAudioFile, QString>
decodeAudioFileToPcm16(const QString &path, int timeoutMs = 30000);

bool savePcm16ToWav(const QByteArray &pcm16, int sampleRate, int channels,
                    const QString &filePath);

bool savePcm16ToM4a(const QByteArray &pcm16, int sampleRate, int channels,
                    const QString &filePath);

using core::AudioSegment;
using core::findBestSilenceSplit;
using core::findLatestSilenceSplit;
using core::findSilenceSplits;
using core::segmentAudioBySilence;

} // namespace zenny
