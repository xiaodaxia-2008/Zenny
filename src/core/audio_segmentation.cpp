#include "audio_segmentation.h"
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <numeric>

namespace zenny::core
{
// ── Silence-based audio segmentation ──────────────────────────────

namespace
{

constexpr int minSegmentSeconds = 5;

struct SilenceRun
{
    int midpoint = 0;
    int sampleCount = 0;
};

float computeFrameRms(std::span<const float> data)
{
    return std::sqrt(
        std::inner_product(data.begin(), data.end(), data.begin(), 0.0f) /
        data.size());
}

std::vector<SilenceRun> findSilenceRuns(std::span<const float> samples,
                                        int sampleRate, int frameMs,
                                        int minSilenceMs, float silenceThresh)
{
    if (sampleRate <= 0 || frameMs <= 0 || minSilenceMs <= 0) {
        return {};
    }

    const int frameSize = sampleRate * frameMs / 1000;
    const int maxPos = samples.size() > static_cast<size_t>(INT_MAX)
                           ? INT_MAX
                           : static_cast<int>(samples.size());
    if (frameSize <= 0 || frameSize > maxPos) {
        return {};
    }

    std::vector<SilenceRun> runs;
    int runFrames = 0;
    int runStart = 0;
    const int requiredFrames = std::max(
        1, minSilenceMs / frameMs + (minSilenceMs % frameMs != 0 ? 1 : 0));

    const auto appendRun = [&]() {
        if (runFrames >= requiredFrames) {
            const int sampleCount = runFrames * frameSize;
            runs.push_back({runStart + sampleCount / 2, sampleCount});
        }
    };

    for (int i = 0; i + frameSize <= maxPos; i += frameSize) {
        if (computeFrameRms(samples.subspan(i, frameSize)) < silenceThresh) {
            if (runFrames == 0) {
                runStart = i;
            }
            ++runFrames;
        }
        else {
            appendRun();
            runFrames = 0;
        }
    }
    appendRun();

    return runs;
}

} // namespace

std::vector<int> findSilenceSplits(std::span<const float> samples,
                                   int sampleRate, int frameMs,
                                   int minSilenceMs, float silenceThresh)
{
    std::vector<int> splits;
    for (const auto &run : findSilenceRuns(samples, sampleRate, frameMs,
                                           minSilenceMs, silenceThresh))
    {
        splits.push_back(run.midpoint);
    }
    return splits;
}

int findBestSilenceSplit(std::span<const float> samples, int sampleRate,
                         int minSample, int maxSample, int frameMs,
                         int minSilenceMs, float silenceThresh)
{
    const int sampleCount = samples.size() > static_cast<size_t>(INT_MAX)
                                ? INT_MAX
                                : static_cast<int>(samples.size());
    minSample = std::clamp(minSample, 0, sampleCount);
    maxSample = std::clamp(maxSample, minSample, sampleCount);

    SilenceRun best;
    for (const auto &run :
         findSilenceRuns(samples.first(maxSample), sampleRate, frameMs,
                         minSilenceMs, silenceThresh))
    {
        if (run.midpoint < minSample) {
            continue;
        }
        if (run.sampleCount > best.sampleCount ||
            (run.sampleCount == best.sampleCount &&
             run.midpoint > best.midpoint))
        {
            best = run;
        }
    }
    return best.midpoint;
}

int findLatestSilenceSplit(std::span<const float> samples, int sampleRate,
                           int minSample, int maxSample, int frameMs,
                           int minSilenceMs, float silenceThresh)
{
    const int sampleCount = samples.size() > static_cast<size_t>(INT_MAX)
                                ? INT_MAX
                                : static_cast<int>(samples.size());
    minSample = std::clamp(minSample, 0, sampleCount);
    maxSample = std::clamp(maxSample, minSample, sampleCount);
    int latest = 0;
    for (const auto &run :
         findSilenceRuns(samples.first(maxSample), sampleRate, frameMs,
                         minSilenceMs, silenceThresh))
    {
        if (run.midpoint < minSample) {
            continue;
        }
        latest = run.midpoint;
    }

    return latest;
}

std::vector<AudioSegment> segmentAudioBySilence(std::span<const float> samples,
                                                int sampleRate,
                                                int maxChunkSeconds,
                                                int frameMs, int minSilenceMs,
                                                float silenceThresh)
{
    std::vector<AudioSegment> blocks;
    if (samples.empty() || sampleRate <= 0 || maxChunkSeconds <= 0) {
        return blocks;
    }

    const std::int64_t maxSamples64 =
        static_cast<std::int64_t>(maxChunkSeconds) * sampleRate;
    const int totalSamples = static_cast<int>(samples.size());
    if (maxSamples64 >= totalSamples) {
        return {{0, totalSamples}};
    }

    const int maxSamples = static_cast<int>(maxSamples64);
    int start = 0;
    while (totalSamples - start > maxSamples) {
        const auto remaining = samples.subspan(static_cast<size_t>(start));
        const int minSplitSamples =
            std::min(maxSamples, minSegmentSeconds * sampleRate);
        int split = findBestSilenceSplit(remaining, sampleRate, minSplitSamples,
                                         maxSamples, frameMs, minSilenceMs,
                                         silenceThresh);
        if (split == 0) {
            split = maxSamples;
        }
        blocks.push_back({start, split});
        start += split;
    }
    blocks.push_back({start, totalSamples - start});

    return blocks;
}

} // namespace zenny::core
