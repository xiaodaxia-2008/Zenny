#include "speaker_embedding.h"
#include "audio_segmentation.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <sherpa-onnx/c-api/c-api.h>

namespace zenny::core
{
struct SpeakerEmbedding::Impl
{
    const SherpaOnnxSpeakerEmbeddingExtractor *extractor = nullptr;
    const SherpaOnnxSpeakerEmbeddingManager *manager = nullptr;
    int dim = 0;

    ~Impl()
    {
        if (manager) {
            SherpaOnnxDestroySpeakerEmbeddingManager(manager);
        }
        if (extractor) {
            SherpaOnnxDestroySpeakerEmbeddingExtractor(extractor);
        }
    }
};

SpeakerEmbedding::SpeakerEmbedding() : m_impl(std::make_unique<Impl>())
{
}

SpeakerEmbedding::~SpeakerEmbedding() = default;

std::expected<std::unique_ptr<SpeakerEmbedding>, std::string>
SpeakerEmbedding::create(const std::filesystem::path &modelPath, int numThreads)
{
    if (!std::filesystem::is_regular_file(modelPath)) {
        return std::unexpected("Speaker embedding model not found");
    }
    auto result = std::unique_ptr<SpeakerEmbedding>(new SpeakerEmbedding);
    const auto path = modelPath.u8string();
    const std::string utf8(reinterpret_cast<const char *>(path.data()),
                           path.size());
    SherpaOnnxSpeakerEmbeddingExtractorConfig config{};
    config.model = utf8.c_str();
    config.num_threads = std::max(1, numThreads);
    config.provider = "cpu";
    result->m_impl->extractor =
        SherpaOnnxCreateSpeakerEmbeddingExtractor(&config);
    if (!result->m_impl->extractor) {
        return std::unexpected("Failed to create speaker embedding extractor");
    }
    result->m_impl->dim =
        SherpaOnnxSpeakerEmbeddingExtractorDim(result->m_impl->extractor);
    result->m_impl->manager =
        SherpaOnnxCreateSpeakerEmbeddingManager(result->m_impl->dim);
    if (!result->m_impl->manager) {
        return std::unexpected("Failed to create speaker embedding manager");
    }
    return result;
}

int SpeakerEmbedding::dimension() const
{
    return m_impl->dim;
}

std::vector<float> SpeakerEmbedding::extract(std::span<const float> samples,
                                             int sampleRate) const
{
    if (samples.empty() || sampleRate <= 0 ||
        samples.size() >
            static_cast<size_t>(std::numeric_limits<int32_t>::max()))
    {
        return {};
    }
    const auto *stream =
        SherpaOnnxSpeakerEmbeddingExtractorCreateStream(m_impl->extractor);
    if (!stream) {
        return {};
    }
    SherpaOnnxOnlineStreamAcceptWaveform(stream, sampleRate, samples.data(),
                                         static_cast<int32_t>(samples.size()));
    SherpaOnnxOnlineStreamInputFinished(stream);
    std::vector<float> result;
    if (SherpaOnnxSpeakerEmbeddingExtractorIsReady(m_impl->extractor, stream)) {
        const auto *embedding =
            SherpaOnnxSpeakerEmbeddingExtractorComputeEmbedding(
                m_impl->extractor, stream);
        if (embedding) {
            result.assign(embedding, embedding + m_impl->dim);
            SherpaOnnxSpeakerEmbeddingExtractorDestroyEmbedding(embedding);
        }
    }
    SherpaOnnxDestroyOnlineStream(stream);
    return result;
}

bool SpeakerEmbedding::add(const std::string &name,
                           std::span<const float> embedding)
{
    return !name.empty() &&
           embedding.size() == static_cast<size_t>(m_impl->dim) &&
           SherpaOnnxSpeakerEmbeddingManagerAdd(m_impl->manager, name.c_str(),
                                                embedding.data()) != 0;
}

std::optional<std::string>
SpeakerEmbedding::find(std::span<const float> embedding, float threshold) const
{
    if (embedding.size() != static_cast<size_t>(m_impl->dim)) {
        return std::nullopt;
    }
    const char *name = SherpaOnnxSpeakerEmbeddingManagerSearch(
        m_impl->manager, embedding.data(), threshold);
    if (!name) {
        return std::nullopt;
    }
    std::string result(name);
    SherpaOnnxSpeakerEmbeddingManagerFreeSearch(name);
    return result;
}

float SpeakerEmbedding::similarity(std::span<const float> a,
                                   std::span<const float> b)
{
    if (a.size() != b.size() || a.empty()) {
        return 0.0F;
    }
    float dot = 0.0F, aa = 0.0F, bb = 0.0F;
    for (size_t i = 0; i < a.size(); ++i) {
        dot += a[i] * b[i];
        aa += a[i] * a[i];
        bb += b[i] * b[i];
    }
    if (aa <= 1e-12F || bb <= 1e-12F) {
        return 0.0F;
    }
    return dot / (std::sqrt(aa) * std::sqrt(bb));
}

std::vector<SpeakerSegment> SpeakerEmbedding::diarize(
    std::span<const float> samples, int sampleRate, float similarityThreshold,
    const std::optional<std::filesystem::path> &vadModel) const
{
    std::vector<SpeakerSegment> result;
    if (samples.empty() || sampleRate <= 0 ||
        samples.size() > static_cast<size_t>(std::numeric_limits<int>::max()))
    {
        return result;
    }

    struct RawSeg
    {
        int start;
        int count;
    };

    std::vector<RawSeg> rawSegments;

    if (vadModel && std::filesystem::is_regular_file(*vadModel) &&
        sampleRate == 16000)
    {
        SherpaOnnxVadModelConfig vadConfig;
        std::memset(&vadConfig, 0, sizeof(vadConfig));
        const auto vadBytes = vadModel->u8string();
        const std::string vadStr(
            reinterpret_cast<const char *>(vadBytes.data()), vadBytes.size());
        vadConfig.silero_vad.model = vadStr.c_str();
        vadConfig.silero_vad.threshold = 0.5F;
        vadConfig.silero_vad.min_silence_duration = 0.3F;
        vadConfig.silero_vad.min_speech_duration = 0.2F;
        vadConfig.silero_vad.window_size = 512;
        vadConfig.silero_vad.max_speech_duration = 15.0F;
        vadConfig.sample_rate = sampleRate;
        vadConfig.num_threads = 2;
        vadConfig.provider = "cpu";

        const auto *vad =
            SherpaOnnxCreateVoiceActivityDetector(&vadConfig, 30.0F);
        if (vad) {
            constexpr int windowSamples = 512;
            const int totalSamples = static_cast<int>(samples.size());
            for (int offset = 0; offset < totalSamples; offset += windowSamples)
            {
                const int count =
                    std::min(windowSamples, totalSamples - offset);
                SherpaOnnxVoiceActivityDetectorAcceptWaveform(
                    vad, samples.data() + offset, count);
                while (!SherpaOnnxVoiceActivityDetectorEmpty(vad)) {
                    const auto *seg = SherpaOnnxVoiceActivityDetectorFront(vad);
                    if (seg) {
                        rawSegments.push_back({seg->start, seg->n});
                        SherpaOnnxDestroySpeechSegment(seg);
                    }
                    SherpaOnnxVoiceActivityDetectorPop(vad);
                }
            }
            SherpaOnnxVoiceActivityDetectorFlush(vad);
            while (!SherpaOnnxVoiceActivityDetectorEmpty(vad)) {
                const auto *seg = SherpaOnnxVoiceActivityDetectorFront(vad);
                if (seg) {
                    rawSegments.push_back({seg->start, seg->n});
                    SherpaOnnxDestroySpeechSegment(seg);
                }
                SherpaOnnxVoiceActivityDetectorPop(vad);
            }
            SherpaOnnxDestroyVoiceActivityDetector(vad);
        }
    }

    if (rawSegments.empty()) {
        const auto segs =
            segmentAudioBySilence(samples, sampleRate, 8, 30, 300, 0.02F);
        for (const auto &s : segs) {
            rawSegments.push_back({s.startSample, s.sampleCount});
        }
    }

    if (rawSegments.empty()) {
        return result;
    }

    struct SpeakerCluster
    {
        int id;
        std::vector<float> centroid;
        int count = 0;
    };

    std::vector<SpeakerCluster> clusters;

    for (const auto &seg : rawSegments) {
        if (seg.count < sampleRate * 2 / 5) { // Skip < 400ms segments
            continue;
        }

        const auto segSpan = samples.subspan(static_cast<size_t>(seg.start),
                                             static_cast<size_t>(seg.count));
        const auto emb = extract(segSpan, sampleRate);
        if (emb.empty()) {
            continue;
        }

        int bestClusterId = -1;
        float bestSim = -1.0F;

        for (const auto &cluster : clusters) {
            const float sim = similarity(emb, cluster.centroid);
            if (sim > bestSim) {
                bestSim = sim;
                bestClusterId = cluster.id;
            }
        }

        if (bestSim >= similarityThreshold && bestClusterId >= 0) {
            // Update cluster centroid
            auto &cluster = clusters[static_cast<size_t>(bestClusterId - 1)];
            for (size_t d = 0; d < emb.size(); ++d) {
                cluster.centroid[d] =
                    (cluster.centroid[d] * cluster.count + emb[d]) /
                    (cluster.count + 1);
            }
            cluster.count++;
        }
        else {
            // Create new speaker
            const int newId = static_cast<int>(clusters.size()) + 1;
            clusters.push_back({newId, emb, 1});
            bestClusterId = newId;
        }

        const int startMs = static_cast<int>(static_cast<int64_t>(seg.start) *
                                             1000 / sampleRate);
        const int endMs = static_cast<int>(
            static_cast<int64_t>(seg.start + seg.count) * 1000 / sampleRate);

        SpeakerSegment diarized;
        diarized.startMs = startMs;
        diarized.endMs = endMs;
        diarized.speakerId = bestClusterId;
        result.push_back(diarized);
    }

    // Merge consecutive segments from the same speaker if gap is small (< 1.5s)
    if (result.size() > 1) {
        std::vector<SpeakerSegment> merged;
        merged.push_back(result.front());

        for (size_t i = 1; i < result.size(); ++i) {
            auto &last = merged.back();
            const auto &curr = result[i];
            if (last.speakerId == curr.speakerId &&
                (curr.startMs - last.endMs <= 1500))
            {
                last.endMs = curr.endMs;
            }
            else {
                merged.push_back(curr);
            }
        }
        result = std::move(merged);
    }

    return result;
}

} // namespace zenny::core
