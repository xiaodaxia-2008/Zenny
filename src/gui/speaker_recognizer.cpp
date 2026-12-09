#include "speaker_recognizer.h"

#include "../core/speaker_embedding.h"
#include "utils.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace zenny
{

SpeakerRecognizer::SpeakerRecognizer(QObject *parent) : QObject(parent)
{
}

SpeakerRecognizer::~SpeakerRecognizer() = default;

std::expected<void, QString> SpeakerRecognizer::init(const QString &modelPath,
                                                     int numThreads)
{
    QString resolvedPath = modelPath;
    if (resolvedPath.isEmpty()) {
        const QString relPath = QStringLiteral(
            "models/sherpa-onnx-campplus-zh-cn-16k-common/"
            "3dspeaker_speech_campplus_sv_zh-cn_16k-common.onnx");

        const QString appPath =
            QDir(QCoreApplication::applicationDirPath()).filePath(relPath);
        const QString dataPath = QDir(appDataDir()).filePath(relPath);
        const QString cwdPath = QDir::current().filePath(relPath);

        if (QFileInfo::exists(appPath)) {
            resolvedPath = appPath;
        }
        else if (QFileInfo::exists(dataPath)) {
            resolvedPath = dataPath;
        }
        else if (QFileInfo::exists(cwdPath)) {
            resolvedPath = cwdPath;
        }
    }

    if (resolvedPath.isEmpty() || !QFileInfo::exists(resolvedPath)) {
        return std::unexpected(
            QStringLiteral("Speaker embedding model not found: %1")
                .arg(resolvedPath.isEmpty() ? QStringLiteral("<default>")
                                            : resolvedPath));
    }

    auto embedding = core::SpeakerEmbedding::create(
        std::filesystem::u8path(resolvedPath.toUtf8().constData()), numThreads);
    if (!embedding) {
        return std::unexpected(QString::fromUtf8(embedding.error()));
    }
    m_embedding = std::move(*embedding);
    return {};
}

bool SpeakerRecognizer::isInitialized() const
{
    return bool(m_embedding);
}

int SpeakerRecognizer::embeddingDim() const
{
    return m_embedding ? m_embedding->dimension() : 0;
}

std::vector<float>
SpeakerRecognizer::extractEmbedding(std::span<const float> samples,
                                    int sampleRate) const
{
    return m_embedding ? m_embedding->extract(samples, sampleRate)
                       : std::vector<float>{};
}

float SpeakerRecognizer::computeSimilarity(std::span<const float> a,
                                           std::span<const float> b)
{
    return core::SpeakerEmbedding::similarity(a, b);
}

bool SpeakerRecognizer::registerSpeaker(const QString &name,
                                        const std::vector<float> &embedding)
{
    return m_embedding &&
           m_embedding->add(name.toUtf8().toStdString(), embedding);
}

std::pair<QString, float>
SpeakerRecognizer::identifySpeaker(const std::vector<float> &embedding,
                                   float threshold) const
{
    if (!m_embedding) {
        return {};
    }
    const auto result = m_embedding->find(embedding, threshold);
    return result ? std::pair{QString::fromUtf8(*result), threshold}
                  : std::pair<QString, float>{};
}

std::vector<DiarizedSegment>
SpeakerRecognizer::diarizeAudio(std::span<const float> samples, int sampleRate,
                                float similarityThreshold) const
{
    if (!m_embedding) {
        return {};
    }
    const QString relative =
        QStringLiteral("models/sherpa-onnx-silero-vad/silero_vad.onnx");
    const QStringList candidates = {
        QDir(QCoreApplication::applicationDirPath()).filePath(relative),
        QDir(appDataDir()).filePath(relative),
        QDir::current().filePath(relative)};
    std::optional<std::filesystem::path> vad;
    for (const auto &candidate : candidates) {
        if (QFileInfo::exists(candidate)) {
            vad = std::filesystem::u8path(candidate.toUtf8().constData());
            break;
        }
    }
    std::vector<DiarizedSegment> output;
    for (const auto &segment :
         m_embedding->diarize(samples, sampleRate, similarityThreshold, vad))
    {
        DiarizedSegment value;
        value.startMs = segment.startMs;
        value.endMs = segment.endMs;
        value.speakerId = segment.speakerId;
        value.speakerName = QStringLiteral("Speaker %1").arg(segment.speakerId);
        output.push_back(std::move(value));
    }
    return output;
}

} // namespace zenny
