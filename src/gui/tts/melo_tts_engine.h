#pragma once

#include "../tts_engine.h"
#include <memory>

namespace zenny::core
{
class TtsModelCache;
}

namespace zenny
{

/// Offline MeloTTS backend running through the bundled sherpa-onnx TTS
/// runtime. The model is loaded lazily on first use and kept resident so
/// repeated requests stay fast.
class MeloTtsEngine final : public TtsEngine
{
public:
    MeloTtsEngine();
    ~MeloTtsEngine() override;

    TtsSynthesisResult synthesize(const QString &text, const QString &voice,
                                  double speed) override;

    QString name() const override
    {
        return QStringLiteral("melo");
    }

    /// True if the model directory exists in the binary or app-data dirs.
    static bool isModelInstalled();

private:
    QString modelDir() const;

    std::unique_ptr<core::TtsModelCache> m_tts;
};

} // namespace zenny
