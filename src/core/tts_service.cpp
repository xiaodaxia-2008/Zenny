#include "tts_service.h"
#include "audio_decode.h"
#include "wav_encoder.h"
#include <algorithm>
#include <cmath>
#include <sherpa-onnx/c-api/c-api.h>
#include <stdexcept>

namespace zenny::core
{
namespace
{
std::string utf8Path(const std::filesystem::path &path)
{
    const auto encoded = path.u8string();
    return {reinterpret_cast<const char *>(encoded.data()), encoded.size()};
}
} // namespace

struct TtsService::Impl
{
    const SherpaOnnxOfflineTts *tts = nullptr;

    ~Impl()
    {
        if (tts) {
            SherpaOnnxDestroyOfflineTts(tts);
        }
    }
};

TtsService::TtsService(const std::filesystem::path &dir)
    : m_impl(std::make_unique<Impl>())
{
    const auto model = dir / "model.onnx", tokens = dir / "tokens.txt",
               lexicon = dir / "lexicon.txt";
    if (!std::filesystem::is_regular_file(model) ||
        !std::filesystem::is_regular_file(tokens))
    {
        throw std::runtime_error("MeloTTS model not installed at " +
                                 utf8Path(dir));
    }
    const auto modelStr = utf8Path(model), tokensStr = utf8Path(tokens),
               lexiconStr = utf8Path(lexicon);
    std::string rules;
    for (const char *name :
         {"date.fst", "number.fst", "phone.fst", "new_heteronym.fst"})
    {
        const auto path = dir / name;
        if (std::filesystem::exists(path)) {
            if (!rules.empty()) {
                rules += ',';
            }
            rules += utf8Path(path);
        }
    }
    SherpaOnnxOfflineTtsConfig config{};
    config.model.vits.model = modelStr.c_str();
    config.model.vits.tokens = tokensStr.c_str();
    config.model.vits.lexicon = lexiconStr.c_str();
    config.model.num_threads = 4;
    config.model.provider = "cpu";
    config.rule_fsts = rules.empty() ? nullptr : rules.c_str();
    config.max_num_sentences = 1;
    config.silence_scale = 0.2F;
    m_impl->tts = SherpaOnnxCreateOfflineTts(&config);
    if (!m_impl->tts) {
        throw std::runtime_error("failed to initialize MeloTTS");
    }
}

TtsService::~TtsService() = default;

TtsAudio TtsService::synthesizeAudio(const std::string &text, float speed)
{
    if (text.empty() || text.size() > 10000 || !std::isfinite(speed) ||
        speed < 0.25F || speed > 4.0F)
    {
        throw std::invalid_argument(
            "text must be nonempty and speed must be 0.25..4");
    }
    SherpaOnnxGenerationConfig config{};
    config.sid = 0;
    config.speed = speed;
    config.silence_scale = 0.2F;
    const auto *audio = SherpaOnnxOfflineTtsGenerateWithConfig(
        m_impl->tts, text.c_str(), &config, nullptr, nullptr);
    if (!audio || audio->n <= 0 || audio->sample_rate <= 0) {
        if (audio) {
            SherpaOnnxDestroyOfflineTtsGeneratedAudio(audio);
        }
        throw std::runtime_error("MeloTTS synthesis failed");
    }
    TtsAudio result{
        std::vector<float>(audio->samples, audio->samples + audio->n),
        audio->sample_rate};
    SherpaOnnxDestroyOfflineTtsGeneratedAudio(audio);
    return result;
}

std::vector<std::uint8_t> TtsService::synthesize(const std::string &text,
                                                 float speed)
{
    const auto audio = synthesizeAudio(text, speed);
    const auto pcmBytes =
        resampleFloatToPcm16(audio.samples, audio.sampleRate, audio.sampleRate);
    auto wav = encodePcm16Wav(pcmBytes, audio.sampleRate, 1);
    if (!wav) {
        throw std::runtime_error(wav.error());
    }
    return std::move(*wav);
}

TtsService &TtsModelCache::get(const std::filesystem::path &modelDir)
{
    if (!m_service || m_modelDir != modelDir) {
        auto next = std::make_unique<TtsService>(modelDir);
        m_service = std::move(next);
        m_modelDir = modelDir;
    }
    return *m_service;
}

TtsAudio TtsModelCache::synthesizeAudio(const std::filesystem::path &modelDir,
                                        const std::string &text, float speed)
{
    std::lock_guard lock(m_mutex);
    return get(modelDir).synthesizeAudio(text, speed);
}

std::vector<std::uint8_t>
TtsModelCache::synthesize(const std::filesystem::path &modelDir,
                          const std::string &text, float speed)
{
    std::lock_guard lock(m_mutex);
    return get(modelDir).synthesize(text, speed);
}
} // namespace zenny::core
