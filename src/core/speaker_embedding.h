#pragma once

#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace zenny::core
{
struct SpeakerSegment
{
    int startMs = 0;
    int endMs = 0;
    int speakerId = 0;
};

class SpeakerEmbedding final
{
public:
    static std::expected<std::unique_ptr<SpeakerEmbedding>, std::string>
    create(const std::filesystem::path &modelPath, int numThreads = 2);
    ~SpeakerEmbedding();

    int dimension() const;
    std::vector<float> extract(std::span<const float> samples,
                               int sampleRate) const;
    bool add(const std::string &name, std::span<const float> embedding);
    std::optional<std::string> find(std::span<const float> embedding,
                                    float threshold) const;
    static float similarity(std::span<const float> a, std::span<const float> b);
    std::vector<SpeakerSegment>
    diarize(std::span<const float> samples, int sampleRate,
            float similarityThreshold = 0.55F,
            const std::optional<std::filesystem::path> &vadModel =
                std::nullopt) const;

private:
    SpeakerEmbedding();
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace zenny::core
