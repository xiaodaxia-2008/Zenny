#include "speech_recognizer.h"

#include "../core/asr_config.h"
#include "utils.h"
#include "app_config.h"
#include "core_offline_speech_recognizer.h"
#include "core_streaming_speech_recognizer.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>

#include <optional>

namespace zenny
{

SpeechRecognizer::SpeechRecognizer(QObject *parent) : QObject(parent)
{
}

SpeechRecognizer::~SpeechRecognizer() = default;

// ── Static factory ────────────────────────────────────────────────
namespace
{

std::optional<SpeechRecognizer::Type> typeFromString(const QString &str)
{
    if (str == QStringLiteral("SenseVoice")) {
        return SpeechRecognizer::Type::SenseVoice;
    }
    if (str == QStringLiteral("FunASRNano")) {
        return SpeechRecognizer::Type::FunASRNano;
    }
    if (str == QStringLiteral("StreamingParaformer")) {
        return SpeechRecognizer::Type::StreamingParaformer;
    }
    return std::nullopt;
}

core::AsrConfig coreConfig(const AsrPreset &preset)
{
    const auto modelDir = std::filesystem::u8path(preset.resolvedModelDir);
    std::vector<std::string> hotwords;
    for (const auto &word : QString::fromStdString(preset.hotwordsText)
                                .split('\n', Qt::SkipEmptyParts))
    {
        hotwords.push_back(word.toUtf8().toStdString());
    }
    auto result =
        core::makeAsrConfig(preset, modelDir.parent_path(), std::move(hotwords))
            .value();
    const QString bundled =
        QDir(QCoreApplication::applicationDirPath())
            .filePath(QStringLiteral(
                "models/sherpa-onnx-silero-vad/silero_vad.onnx"));
    const QString user =
        QDir(appDataDir())
            .filePath(QStringLiteral(
                "models/sherpa-onnx-silero-vad/silero_vad.onnx"));
    const QString vad = QFileInfo::exists(bundled) ? bundled : user;
    if (QFileInfo::exists(vad)) {
        result.vadModelPath = std::filesystem::u8path(vad.toUtf8().constData());
    }
    return result;
}

} // namespace

std::expected<std::unique_ptr<SpeechRecognizer>, QString>
SpeechRecognizer::createFromPreset(const AsrPreset &preset, QObject *parent,
                                   bool startRecognizer)
{
    const auto type = typeFromString(QString::fromStdString(preset.type));
    if (!type) {
        return std::unexpected(QStringLiteral("Unsupported model type: %1")
                                   .arg(QString::fromStdString(preset.type)));
    }

    AsrPreset resolved = preset;
    const QString dirName = QString::fromStdString(preset.modelDirName);
    if (dirName.isEmpty()) {
        return std::unexpected(QStringLiteral("Model directory not set."));
    }

    // Try bundled models in the executable directory first, then fall
    // back to the user's app data cache (e.g. runtime downloads).
    const QString exeModelDir =
        QDir(QCoreApplication::applicationDirPath())
            .filePath(QStringLiteral("models/%1").arg(dirName));
    const QString dataModelDir =
        QDir(appDataDir()).filePath(QStringLiteral("models/%1").arg(dirName));
    const QString modelDir =
        QFileInfo::exists(exeModelDir) ? exeModelDir : dataModelDir;
    resolved.resolvedModelDir = modelDir.toStdString();

    for (const auto &[key, relative] : preset.files) {
        resolved.resolvedFiles[key] =
            QDir(modelDir)
                .filePath(QString::fromStdString(relative))
                .toStdString();
    }

    if (preset.hotwordsSupport) {
        QStringList lines;
        for (const auto &item : appConfig().settings.hotwords) {
            const QString line = QString::fromStdString(item).trimmed();
            if (!line.isEmpty()) {
                lines.append(line);
            }
        }
        resolved.hotwordsText = lines.join(QLatin1Char('\n')).toStdString();
    }

    std::unique_ptr<SpeechRecognizer> r;
    switch (*type) {
    case SpeechRecognizer::Type::StreamingParaformer:
        r = std::make_unique<CoreStreamingSpeechRecognizer>(
            coreConfig(resolved), parent);
        break;
    case SpeechRecognizer::Type::SenseVoice:
    case SpeechRecognizer::Type::FunASRNano:
        r = std::make_unique<CoreOfflineSpeechRecognizer>(coreConfig(resolved),
                                                          parent);
        break;
    }
    if (!r) {
        return std::unexpected(QString());
    }
    r->m_preset = std::move(resolved);
    if (startRecognizer) {
        auto startResult = r->start();
        if (!startResult) {
            return std::unexpected(startResult.error());
        }
    }
    return r;
}

} // namespace zenny
