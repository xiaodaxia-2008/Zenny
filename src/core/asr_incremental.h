#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace zenny::core
{
class AsrService;

// One offline recognition session. PCM is interleaved; all chunks in a session
// must use the same sample rate and channel count. The returned text contains
// completed segments and can be published as an intermediate result.
class AsrIncremental final
{
public:
    explicit AsrIncremental(AsrService &service,
                            std::optional<std::chrono::seconds> maxDuration =
                                std::chrono::minutes(10));
    std::string accept(std::span<const std::int16_t> samples, int rate,
                       int channels);
    std::string finish();
    void reset();

private:
    AsrService &m_service;
    std::optional<std::chrono::seconds> m_maxDuration;
    std::vector<std::int16_t> m_samples;
    std::string m_text;
    std::size_t m_totalSamples = 0;
    int m_rate = 0;
    int m_channels = 0;
};
} // namespace zenny::core
