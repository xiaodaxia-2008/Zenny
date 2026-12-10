#include "asr_service.h"
#include "ffmpeg_decode.h"

#include <sherpa-onnx/c-api/c-api.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <unordered_map>

namespace zenny::core
{
namespace
{
std::uint16_t u16(const std::uint8_t *p)
{
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

std::string utf8Path(const std::filesystem::path &path)
{
    const auto value = path.u8string();
    return {reinterpret_cast<const char *>(value.data()), value.size()};
}

} // namespace

struct AsrService::Impl
{
    std::filesystem::path root;
    std::string language;
    int sampleRate = 16000;
    int featureDim = 80;
    int threads = 2;
    const SherpaOnnxOfflineRecognizer *recognizer = nullptr;
    const SherpaOnnxOnlineRecognizer *online = nullptr;
    const SherpaOnnxOnlineStream *stream = nullptr;
    std::size_t streamSamples = 0;
    int streamRate = 0;
    int streamChannels = 0;
    std::optional<std::chrono::seconds> streamMaxDuration;
    const SherpaOnnxOfflinePunctuation *punctuation = nullptr;
    const SherpaOnnxVoiceActivityDetector *vad = nullptr;
    std::unordered_map<std::string, std::string> paths;
    std::string systemPrompt, userPrompt, hotwords, modelingUnit;

    ~Impl()
    {
        if (recognizer) {
            SherpaOnnxDestroyOfflineRecognizer(recognizer);
        }
        if (stream) {
            SherpaOnnxDestroyOnlineStream(stream);
        }
        if (online) {
            SherpaOnnxDestroyOnlineRecognizer(online);
        }
        if (punctuation) {
            SherpaOnnxDestroyOfflinePunctuation(punctuation);
        }
        if (vad) {
            SherpaOnnxDestroyVoiceActivityDetector(vad);
        }
    }
};

AsrService::AsrService(const AsrConfig &config)
    : m_impl(std::make_unique<Impl>())
{
    m_impl->root = config.modelsDir;
    const auto dir =
        m_impl->root / std::filesystem::u8path(config.modelDirName);
    auto path = [&](const char *key, const std::string &relative,
                    bool directory = false) -> const char * {
        const auto resolved = dir / std::filesystem::u8path(relative);
        if (relative.empty() ||
            (directory ? !std::filesystem::is_directory(resolved)
                       : !std::filesystem::is_regular_file(resolved)))
        {
            throw std::runtime_error(std::string("missing ASR model file ") +
                                     key + ": " + utf8Path(resolved));
        }
        return m_impl->paths.emplace(key, utf8Path(resolved))
            .first->second.c_str();
    };
    m_impl->sampleRate = config.sampleRate;
    m_impl->featureDim = config.featureDim;
    m_impl->threads = std::max(1, config.numThreads);
    m_impl->language = config.language;
    m_impl->modelingUnit = config.modelingUnit;
    if (config.model == AsrModel::StreamingParaformer) {
        SherpaOnnxOnlineRecognizerConfig cfg{};
        cfg.feat_config.sample_rate = m_impl->sampleRate;
        cfg.feat_config.feature_dim = m_impl->featureDim;
        cfg.model_config.paraformer.encoder =
            path("encoderFile", config.files.encoder);
        cfg.model_config.paraformer.decoder =
            path("decoderFile", config.files.decoder);
        cfg.model_config.tokens = path("tokensFile", config.files.tokens);
        cfg.model_config.provider = "cpu";
        cfg.model_config.num_threads = m_impl->threads;
        cfg.model_config.modeling_unit = m_impl->modelingUnit.c_str();
        cfg.decoding_method = "greedy_search";
        cfg.max_active_paths = 4;
        m_impl->online = SherpaOnnxCreateOnlineRecognizer(&cfg);
        if (!m_impl->online) {
            throw std::runtime_error(
                "failed to initialize Paraformer recognizer");
        }
    }
    else {

        SherpaOnnxOfflineRecognizerConfig cfg{};
        cfg.feat_config.sample_rate = m_impl->sampleRate;
        cfg.feat_config.feature_dim = m_impl->featureDim;
        if (config.model == AsrModel::SenseVoice) {
            cfg.model_config.sense_voice.model =
                path("senseVoiceModelFile", config.files.senseVoiceModel);
            cfg.model_config.sense_voice.language = m_impl->language.c_str();
            cfg.model_config.sense_voice.use_itn =
                config.senseVoiceUseItn ? 1 : 0;
            cfg.model_config.tokens = path("tokensFile", config.files.tokens);
        }
        else {
            auto &nano = cfg.model_config.funasr_nano;
            nano.encoder_adaptor = path("funasrEncoderAdaptorFile",
                                        config.files.funAsrEncoderAdaptor);
            nano.llm = path("funasrLlmFile", config.files.funAsrLlm);
            nano.embedding =
                path("funasrEmbeddingFile", config.files.funAsrEmbedding);
            nano.tokenizer =
                path("funasrTokenizerFile", config.files.funAsrTokenizer, true);
            m_impl->systemPrompt = config.funAsrSystemPrompt;
            m_impl->userPrompt = config.funAsrUserPrompt;
            for (const auto &word : config.hotwords) {
                if (!m_impl->hotwords.empty()) {
                    m_impl->hotwords += '\n';
                }
                m_impl->hotwords += word;
            }
            nano.system_prompt = m_impl->systemPrompt.c_str();
            nano.user_prompt = m_impl->userPrompt.c_str();
            nano.hotwords =
                m_impl->hotwords.empty() ? nullptr : m_impl->hotwords.c_str();
            nano.max_new_tokens = config.funAsrMaxNewTokens;
            nano.temperature = config.funAsrTemperature;
            nano.top_p = config.funAsrTopP;
            nano.seed = config.funAsrSeed;
            nano.language = m_impl->language.c_str();
            nano.itn = config.funAsrItn ? 1 : 0;
        }
        cfg.model_config.provider = "cpu";
        cfg.model_config.num_threads = m_impl->threads;
        cfg.model_config.modeling_unit = m_impl->modelingUnit.c_str();
        cfg.decoding_method = "greedy_search";
        cfg.max_active_paths = 4;
        m_impl->recognizer = SherpaOnnxCreateOfflineRecognizer(&cfg);
        if (!m_impl->recognizer) {
            throw std::runtime_error("failed to initialize offline recognizer");
        }
    }
    if (!config.files.punctuationModel.empty()) {
        const auto punctPath =
            dir / std::filesystem::u8path(config.files.punctuationModel);
        if (std::filesystem::is_regular_file(punctPath)) {
            const auto punct = utf8Path(punctPath);
            SherpaOnnxOfflinePunctuationConfig cfg{};
            cfg.model.ct_transformer = punct.c_str();
            cfg.model.provider = "cpu";
            cfg.model.num_threads = m_impl->threads;
            m_impl->punctuation = SherpaOnnxCreateOfflinePunctuation(&cfg);
        }
    }
    if (!m_impl->online && m_impl->sampleRate == 16000) {
        const auto vadPath = config.vadModelPath.value_or(
            m_impl->root / "sherpa-onnx-silero-vad" / "silero_vad.onnx");
        if (std::filesystem::is_regular_file(vadPath)) {
            const auto vadModel = utf8Path(vadPath);
            SherpaOnnxVadModelConfig cfg{};
            cfg.silero_vad.model = vadModel.c_str();
            cfg.silero_vad.threshold = 0.5F;
            cfg.silero_vad.min_silence_duration = 0.3F;
            cfg.silero_vad.min_speech_duration = 0.1F;
            cfg.silero_vad.window_size = 512;
            cfg.silero_vad.max_speech_duration = 36.0F;
            cfg.sample_rate = 16000;
            cfg.num_threads = m_impl->threads;
            cfg.provider = "cpu";
            m_impl->vad = SherpaOnnxCreateVoiceActivityDetector(&cfg, 30.0F);
        }
    }
}

AsrService::~AsrService() = default;

bool AsrService::streaming() const
{
    return m_impl->stream != nullptr;
}

bool AsrService::supportsStreaming() const
{
    return m_impl->online != nullptr;
}

void AsrService::cancelStream()
{
    if (m_impl->stream) {
        SherpaOnnxDestroyOnlineStream(m_impl->stream);
        m_impl->stream = nullptr;
    }
    m_impl->streamSamples = 0;
    m_impl->streamRate = 0;
    m_impl->streamChannels = 0;
}

void AsrService::startStream(std::optional<std::chrono::seconds> maxDuration)
{
    if (maxDuration && maxDuration->count() <= 0) {
        throw std::invalid_argument("ASR duration limit must be positive");
    }
    if (!m_impl->online) {
        throw std::runtime_error(
            "selected ASR model does not support streaming");
    }
    if (m_impl->stream) {
        throw std::runtime_error("a streaming session is already active");
    }
    m_impl->stream = SherpaOnnxCreateOnlineStream(m_impl->online);
    if (!m_impl->stream) {
        throw std::runtime_error("failed to create ASR stream");
    }
    m_impl->streamSamples = 0;
    m_impl->streamMaxDuration = maxDuration;
}

std::string AsrService::acceptStream(std::span<const std::uint8_t> pcm)
{
    if (!m_impl->stream) {
        throw std::runtime_error("no active streaming session");
    }
    if (pcm.empty() || pcm.size() % 2 != 0 || pcm.size() > 16000 * 2 * 30) {
        throw std::invalid_argument(
            "stream chunk must be 16 kHz mono PCM16 and at most 30 seconds");
    }
    std::vector<std::int16_t> samples(pcm.size() / 2);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        samples[i] = static_cast<std::int16_t>(u16(pcm.data() + i * 2));
    }
    return acceptStream(samples, 16000, 1);
}

std::string AsrService::acceptStream(std::span<const std::int16_t> pcm,
                                     int sampleRate, int channels)
{
    if (!m_impl->stream) {
        throw std::runtime_error("no active streaming session");
    }
    if (sampleRate < 8000 || sampleRate > 192000 || channels < 1 ||
        channels > 32 || pcm.empty() || pcm.size() % channels != 0)
    {
        throw std::invalid_argument("invalid streaming PCM format");
    }
    const auto frames = pcm.size() / static_cast<std::size_t>(channels);
    if (frames > static_cast<std::size_t>(sampleRate) * 30) {
        throw std::invalid_argument("stream chunk exceeds 30 seconds");
    }
    if (m_impl->streamRate && (m_impl->streamRate != sampleRate ||
                               m_impl->streamChannels != channels))
    {
        throw std::invalid_argument("PCM format changed during ASR session");
    }
    if (m_impl->streamMaxDuration &&
        static_cast<std::uint64_t>(m_impl->streamSamples) + frames >
            static_cast<std::uint64_t>(sampleRate) *
                m_impl->streamMaxDuration->count())
    {
        throw std::invalid_argument("stream exceeds 10 minutes");
    }
    std::vector<float> samples(frames);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        std::int64_t sum = 0;
        for (int channel = 0; channel < channels; ++channel) {
            sum += pcm[frame * channels + channel];
        }
        samples[frame] = static_cast<float>(sum) / (channels * 32768.0F);
    }
    SherpaOnnxOnlineStreamAcceptWaveform(m_impl->stream, sampleRate,
                                         samples.data(),
                                         static_cast<int32_t>(frames));
    m_impl->streamRate = sampleRate;
    m_impl->streamChannels = channels;
    m_impl->streamSamples += frames;
    while (SherpaOnnxIsOnlineStreamReady(m_impl->online, m_impl->stream)) {
        SherpaOnnxDecodeOnlineStream(m_impl->online, m_impl->stream);
    }
    const auto *result =
        SherpaOnnxGetOnlineStreamResult(m_impl->online, m_impl->stream);
    const std::string text = result && result->text ? result->text : "";
    if (result) {
        SherpaOnnxDestroyOnlineRecognizerResult(result);
    }
    return text;
}

std::string AsrService::finishStream(bool addPunctuation)
{
    if (!m_impl->stream) {
        throw std::runtime_error("no active streaming session");
    }
    const int rate = m_impl->streamRate ? m_impl->streamRate : 16000;
    // Feed 1s of trailing silence so streaming models flush their lookahead
    // window and do not drop the final syllable.
    const std::vector<float> silence(static_cast<std::size_t>(rate), 0.0F);
    SherpaOnnxOnlineStreamAcceptWaveform(m_impl->stream, rate, silence.data(),
                                         static_cast<int32_t>(silence.size()));
    SherpaOnnxOnlineStreamInputFinished(m_impl->stream);
    while (SherpaOnnxIsOnlineStreamReady(m_impl->online, m_impl->stream)) {
        SherpaOnnxDecodeOnlineStream(m_impl->online, m_impl->stream);
    }
    const auto *result =
        SherpaOnnxGetOnlineStreamResult(m_impl->online, m_impl->stream);
    std::string text = result && result->text ? result->text : "";
    if (result) {
        SherpaOnnxDestroyOnlineRecognizerResult(result);
    }
    SherpaOnnxDestroyOnlineStream(m_impl->stream);
    m_impl->stream = nullptr;
    m_impl->streamSamples = 0;
    m_impl->streamRate = 0;
    m_impl->streamChannels = 0;
    if (addPunctuation && m_impl->punctuation && !text.empty()) {
        const auto *punct =
            SherpaOfflinePunctuationAddPunct(m_impl->punctuation, text.c_str());
        if (punct) {
            text = punct;
            SherpaOfflinePunctuationFreeText(punct);
        }
    }
    return text;
}

std::string AsrService::transcribeAudio(std::span<const std::uint8_t> data)
{
    const auto decoded = decodeRecognitionAudio(data);
    if (!decoded) {
        throw std::runtime_error(decoded.error());
    }
    return transcribePcm(decoded->samples, decoded->sampleRate);
}

std::string AsrService::transcribePcm(std::span<const std::int16_t> samples,
                                      int rate, bool addPunctuation)
{
    if (samples.empty() || rate < 8000 || rate > 192000 ||
        samples.size() > static_cast<std::size_t>(rate) * 600)
    {
        throw std::runtime_error(
            "audio must be non-empty, 8-192 kHz, and at most 10 minutes");
    }
    std::vector<float> floats;
    floats.reserve(samples.size());
    for (auto sample : samples) {
        floats.push_back(sample / 32768.0F);
    }
    std::string text;
    if (m_impl->online) {
        const auto *stream = SherpaOnnxCreateOnlineStream(m_impl->online);
        if (!stream) {
            throw std::runtime_error("failed to create online ASR stream");
        }
        const std::size_t chunkSize = static_cast<std::size_t>(rate);
        for (std::size_t start = 0; start < floats.size(); start += chunkSize) {
            const auto count = std::min(chunkSize, floats.size() - start);
            SherpaOnnxOnlineStreamAcceptWaveform(stream, rate,
                                                 floats.data() + start,
                                                 static_cast<int32_t>(count));
            while (SherpaOnnxIsOnlineStreamReady(m_impl->online, stream)) {
                SherpaOnnxDecodeOnlineStream(m_impl->online, stream);
            }
        }
        const std::vector<float> silence(static_cast<std::size_t>(rate / 2),
                                         0.0F);
        SherpaOnnxOnlineStreamAcceptWaveform(
            stream, rate, silence.data(), static_cast<int32_t>(silence.size()));
        SherpaOnnxOnlineStreamInputFinished(stream);
        while (SherpaOnnxIsOnlineStreamReady(m_impl->online, stream)) {
            SherpaOnnxDecodeOnlineStream(m_impl->online, stream);
        }
        const auto *result =
            SherpaOnnxGetOnlineStreamResult(m_impl->online, stream);
        if (result) {
            if (result->text) {
                text = result->text;
            }
            SherpaOnnxDestroyOnlineRecognizerResult(result);
        }
        SherpaOnnxDestroyOnlineStream(stream);
    }
    else {
        // Bound offline decode to 18 seconds, preferring a silence before the
        // boundary.
        const std::size_t maxChunk = static_cast<std::size_t>(rate) * 18;
        const std::size_t minChunk = static_cast<std::size_t>(rate) * 5;
        const std::size_t frame = std::max<std::size_t>(
            1, static_cast<std::size_t>(rate) * 30 / 1000);
        std::vector<std::pair<std::size_t, std::size_t>> ranges;
        if (m_impl->vad && rate == 16000) {
            SherpaOnnxVoiceActivityDetectorReset(m_impl->vad);
            auto collect = [&] {
                while (!SherpaOnnxVoiceActivityDetectorEmpty(m_impl->vad)) {
                    const auto *segment =
                        SherpaOnnxVoiceActivityDetectorFront(m_impl->vad);
                    if (segment && segment->start >= 0 && segment->n > 0) {
                        const auto begin =
                            static_cast<std::size_t>(segment->start);
                        const auto end = std::min(
                            floats.size(),
                            begin + static_cast<std::size_t>(segment->n));
                        if (begin < end) {
                            ranges.emplace_back(begin, end);
                        }
                    }
                    if (segment) {
                        SherpaOnnxDestroySpeechSegment(segment);
                    }
                    SherpaOnnxVoiceActivityDetectorPop(m_impl->vad);
                }
            };
            for (std::size_t offset = 0; offset < floats.size(); offset += 512)
            {
                const auto count =
                    std::min<std::size_t>(512, floats.size() - offset);
                SherpaOnnxVoiceActivityDetectorAcceptWaveform(
                    m_impl->vad, floats.data() + offset,
                    static_cast<int32_t>(count));
                collect();
            }
            SherpaOnnxVoiceActivityDetectorFlush(m_impl->vad);
            collect();
            SherpaOnnxVoiceActivityDetectorReset(m_impl->vad);
        }
        std::vector<std::pair<std::size_t, std::size_t>> spans;
        if (ranges.empty()) {
            spans.emplace_back(0, floats.size());
        }
        else {
            std::size_t start = ranges.front().first,
                        end = ranges.front().second;
            for (std::size_t i = 1; i < ranges.size(); ++i) {
                if (end - start >= static_cast<std::size_t>(rate) * 10 &&
                    ranges[i].second - start > maxChunk)
                {
                    const auto padding = static_cast<std::size_t>(rate) / 10;
                    spans.emplace_back(start > padding ? start - padding : 0,
                                       std::min(floats.size(), end + padding));
                    start = ranges[i].first;
                }
                end = ranges[i].second;
            }
            const auto padding = static_cast<std::size_t>(rate) / 10;
            spans.emplace_back(start > padding ? start - padding : 0,
                               std::min(floats.size(), end + padding));
        }
        for (const auto &[spanStart, spanEnd] : spans) {
            for (std::size_t start = spanStart; start < spanEnd;) {
                std::size_t end = std::min(start + maxChunk, spanEnd);
                if (end < spanEnd) {
                    std::size_t run = 0, bestRun = 0, best = 0;
                    for (std::size_t p = start + minChunk; p + frame <= end;
                         p += frame)
                    {
                        double energy = 0;
                        for (std::size_t i = p; i < p + frame; ++i) {
                            energy += floats[i] * floats[i];
                        }
                        if (std::sqrt(energy / frame) < 0.02) {
                            ++run;
                            if (run >= 10 && run >= bestRun) {
                                bestRun = run;
                                best = p + frame - run * frame / 2;
                            }
                        }
                        else {
                            run = 0;
                        }
                    }
                    if (best > start) {
                        end = best;
                    }
                }
                const auto *stream =
                    SherpaOnnxCreateOfflineStream(m_impl->recognizer);
                if (!stream) {
                    throw std::runtime_error("failed to create ASR stream");
                }
                SherpaOnnxAcceptWaveformOffline(
                    stream, rate, floats.data() + start,
                    static_cast<int32_t>(end - start));
                SherpaOnnxDecodeOfflineStream(m_impl->recognizer, stream);
                const auto *result = SherpaOnnxGetOfflineStreamResult(stream);
                if (result && result->text) {
                    text += result->text;
                }
                if (result) {
                    SherpaOnnxDestroyOfflineRecognizerResult(result);
                }
                SherpaOnnxDestroyOfflineStream(stream);
                start = end;
            }
        }
    }
    for (auto pos = text.find("/sil"); pos != std::string::npos;
         pos = text.find("/sil"))
    {
        text.erase(pos, 4);
    }
    if (addPunctuation && m_impl->punctuation && !text.empty()) {
        const auto *punct =
            SherpaOfflinePunctuationAddPunct(m_impl->punctuation, text.c_str());
        if (punct) {
            text = punct;
            SherpaOfflinePunctuationFreeText(punct);
        }
    }
    return text;
}
} // namespace zenny::core
