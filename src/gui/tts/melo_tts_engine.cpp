#include "melo_tts_engine.h"

#include "../app_config.h"
#include "../logging.h"
#include "../utils.h"
#include "tts_audio.h"

#include "../../core/tts_service.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStringList>

#include <cstring>

namespace zenny
{

namespace
{

QString resolveModelDir(const QString &dirName)
{
    if (dirName.isEmpty()) {
        return {};
    }
    const QString exeDir =
        QDir(QCoreApplication::applicationDirPath())
            .filePath(QStringLiteral("models/%1").arg(dirName));
    if (QFileInfo(exeDir).isDir()) {
        return exeDir;
    }
    return QDir(appDataDir())
        .filePath(QStringLiteral("models/%1").arg(dirName));
}

} // namespace

MeloTtsEngine::MeloTtsEngine() : m_tts(std::make_unique<core::TtsModelCache>())
{
}

MeloTtsEngine::~MeloTtsEngine() = default;

QString MeloTtsEngine::modelDir() const
{
    return resolveModelDir(
        QString::fromStdString(appConfig().settings.ttsMeloModelDirName));
}

bool MeloTtsEngine::isModelInstalled()
{
    const QString dir = resolveModelDir(
        QString::fromStdString(appConfig().settings.ttsMeloModelDirName));
    if (dir.isEmpty()) {
        return false;
    }
    return QFileInfo(QDir(dir).filePath(QStringLiteral("model.onnx")))
               .isFile() &&
           QFileInfo(QDir(dir).filePath(QStringLiteral("tokens.txt"))).isFile();
}

TtsSynthesisResult MeloTtsEngine::synthesize(const QString &text,
                                             const QString &voice, double speed)
{
    Q_UNUSED(voice);
    TtsSynthesisResult result;
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        result.error = QStringLiteral("Cannot synthesize empty text.");
        return result;
    }
    try {
        const auto dir = modelDir().toUtf8();
        const auto audio = m_tts->synthesizeAudio(
            std::filesystem::u8path(dir.constData()),
            trimmed.toUtf8().toStdString(),
            static_cast<float>(std::clamp(speed, 0.25, 4.0)));
        result.pcm24k = resampleFloatToInt16(
            audio.samples.data(), static_cast<int>(audio.samples.size()),
            audio.sampleRate, 24000);
        if (result.pcm24k.isEmpty()) {
            result.error = QStringLiteral("MeloTTS produced no audio.");
        }
    }
    catch (const std::exception &ex) {
        result.error = QString::fromUtf8(ex.what());
    }
    return result;
}
} // namespace zenny
