#include "asr_incremental.h"
#include "asr_service.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace zenny::core
{
namespace
{
std::size_t findSplit(std::span<const std::int16_t> samples, int rate)
{
    const auto frame = std::max<std::size_t>(1, rate * 30 / 1000);
    const auto minimum = static_cast<std::size_t>(rate) * 5;
    std::size_t run = 0, bestRun = 0, best = 0;
    for (std::size_t pos = minimum; pos + frame <= samples.size(); pos += frame)
    {
        double energy = 0;
        for (std::size_t i = pos; i < pos + frame; ++i) {
            const double sample = samples[i] / 32768.0;
            energy += sample * sample;
        }
        if (std::sqrt(energy / frame) < 0.02) {
            ++run;
            if (run >= 10 && run >= bestRun) {
                bestRun = run;
                best = pos + frame - run * frame / 2;
            }
        }
        else {
            run = 0;
        }
    }
    return best ? best : samples.size();
}
} // namespace

AsrIncremental::AsrIncremental(AsrService &service,
                               std::optional<std::chrono::seconds> maxDuration)
    : m_service(service), m_maxDuration(maxDuration)
{
    if (service.supportsStreaming()) {
        throw std::invalid_argument(
            "offline ASR session requires an offline model");
    }
    if (maxDuration && maxDuration->count() <= 0) {
        throw std::invalid_argument("ASR duration limit must be positive");
    }
}

std::string AsrIncremental::accept(std::span<const std::int16_t> samples,
                                   int rate, int channels)
{
    if (rate < 8000 || rate > 192000 || channels < 1 || channels > 32 ||
        samples.size() % static_cast<std::size_t>(channels) != 0)
    {
        throw std::invalid_argument("invalid PCM sample rate or channel count");
    }
    if (m_rate && (m_rate != rate || m_channels != channels)) {
        throw std::invalid_argument("PCM format changed during ASR session");
    }
    const auto frames = samples.size() / static_cast<std::size_t>(channels);
    if (m_maxDuration &&
        (static_cast<std::uint64_t>(m_totalSamples) + frames >
         static_cast<std::uint64_t>(rate) * m_maxDuration->count()))
    {
        throw std::invalid_argument("ASR session exceeds 10 minutes");
    }
    m_rate = rate;
    m_channels = channels;
    m_totalSamples += frames;
    m_samples.reserve(m_samples.size() + frames);
    for (std::size_t i = 0; i < frames; ++i) {
        std::int64_t sum = 0;
        for (int c = 0; c < channels; ++c) {
            sum += samples[i * channels + c];
        }
        m_samples.push_back(static_cast<std::int16_t>(sum / channels));
    }
    const auto maxChunk = static_cast<std::size_t>(rate) * 18;
    while (m_samples.size() >= maxChunk) {
        const auto split = findSplit({m_samples.data(), maxChunk}, rate);
        m_text += m_service.transcribePcm({m_samples.data(), split}, rate);
        m_samples.erase(m_samples.begin(), m_samples.begin() + split);
    }
    return m_text;
}

std::string AsrIncremental::finish()
{
    if (!m_samples.empty()) {
        m_text += m_service.transcribePcm(m_samples, m_rate);
    }
    auto result = m_text;
    reset();
    return result;
}

void AsrIncremental::reset()
{
    m_samples.clear();
    m_text.clear();
    m_totalSamples = 0;
    m_rate = 0;
    m_channels = 0;
}
} // namespace zenny::core
