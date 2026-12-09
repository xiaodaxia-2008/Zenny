#include "edge_tts_engine.h"

#include "../../core/edge_tts.h"
#include "../app_config.h"
#include "../logging.h"

#include <algorithm>
#include <cstdint>

namespace zenny
{

namespace
{

bool isDefaultOpenAiVoice(const QString &voice)
{
    for (const char *name :
         {"alloy", "echo", "fable", "onyx", "nova", "shimmer"})
    {
        if (voice.compare(QLatin1String(name), Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    return false;
}

} // namespace

TtsSynthesisResult EdgeTtsEngine::synthesize(const QString &text,
                                             const QString &voice, double speed)
{
    TtsSynthesisResult result;
    QString selectedVoice = voice.trimmed();
    if (selectedVoice.isEmpty() || isDefaultOpenAiVoice(selectedVoice)) {
        selectedVoice =
            QString::fromStdString(appConfig().settings.ttsEdgeVoice);
    }
    if (selectedVoice.isEmpty()) {
        result.error = QStringLiteral("No edge-tts voice configured.");
        return result;
    }
    if (text.trimmed().isEmpty()) {
        result.error = QStringLiteral("Cannot synthesize empty text.");
        return result;
    }
    try {
        const auto pcm = core::edgeSynthesizePcm(
            text.trimmed().toUtf8().toStdString(),
            selectedVoice.toUtf8().toStdString(), std::clamp(speed, 0.25, 4.0));
        result.pcm24k = QByteArray(reinterpret_cast<const char *>(pcm.data()),
                                   static_cast<qsizetype>(pcm.size()));
    }
    catch (const std::exception &error) {
        result.error = QString::fromUtf8(error.what());
    }
    return result;
}
} // namespace zenny
