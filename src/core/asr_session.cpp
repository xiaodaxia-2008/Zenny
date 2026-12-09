#include "asr_session.h"
#include "asr_incremental.h"
#include <algorithm>
#include <stdexcept>

namespace zenny::core
{
AsrSession::AsrSession(const AsrConfig &config,
                       std::optional<std::chrono::seconds> maxDuration)
    : m_service(config), m_maxDuration(maxDuration)
{
    if (m_service.supportsStreaming()) {
        m_service.startStream(maxDuration);
    }
    else {
        m_offline = std::make_unique<AsrIncremental>(m_service, maxDuration);
    }
}

AsrSession::~AsrSession() = default;

std::string AsrSession::accept(std::span<const std::uint8_t> pcm, int rate,
                               int channels)
{
    if (rate < 8000 || rate > 192000 || channels < 1 || channels > 32 ||
        pcm.size() % (2 * channels)) {
        throw std::invalid_argument("invalid PCM16 format");
    }
    std::vector<std::int16_t> samples(pcm.size() / 2);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto value = static_cast<std::uint16_t>(pcm[2 * i]) |
                           (static_cast<std::uint16_t>(pcm[2 * i + 1]) << 8);
        samples[i] = static_cast<std::int16_t>(value);
    }
    if (m_offline) {
        return m_offline->accept(samples, rate, channels);
    }
    std::string result;
    const auto chunkSize = static_cast<std::size_t>(rate) * channels * 30;
    for (std::size_t pos = 0; pos < samples.size(); pos += chunkSize) {
        const auto count = std::min(chunkSize, samples.size() - pos);
        result = m_service.acceptStream({samples.data() + pos, count}, rate, channels);
    }
    return result;
}

std::string AsrSession::finish()
{
    return m_offline ? m_offline->finish() : m_service.finishStream();
}

void AsrSession::reset()
{
    if (m_offline) {
        m_offline->reset();
    }
    else {
        m_service.cancelStream();
        m_service.startStream(m_maxDuration);
    }
}

bool AsrSession::streaming() const { return m_service.supportsStreaming(); }
} // namespace zenny::core
