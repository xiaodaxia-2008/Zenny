#include "recording_service.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace zenny::core
{
RecordingService::RecordingService(std::unique_ptr<AudioCapture> capture)
    : m_capture(std::move(capture))
{
    if (!m_capture) {
        throw std::invalid_argument("audio capture is required");
    }
}

RecordingService::~RecordingService()
{
    m_capture->stop();
}

std::expected<void, std::string>
RecordingService::start(RecordingOptions options)
{
    std::lock_guard lock(m_mutex);
    if (m_recording) {
        return std::unexpected("already recording");
    }
    if (options.sampleRate <= 0 || options.channels <= 0 ||
        (options.maxSamples && *options.maxSamples == 0))
    {
        return std::unexpected("invalid recording options");
    }
    m_options = std::move(options);
    {
        std::lock_guard samplesLock(m_samplesMutex);
        m_samples.clear();
        m_exceededLimit = false;
    }
    const auto ec = m_capture->start(
        m_options.sampleRate, m_options.channels,
        [this](std::span<const std::int16_t> data) {
            if (m_options.onSamples) {
                m_options.onSamples(data);
            }
            if (!m_options.retainSamples) {
                return;
            }
            std::lock_guard samplesLock(m_samplesMutex);
            const auto remaining =
                m_options.maxSamples ? *m_options.maxSamples - m_samples.size()
                                     : data.size();
            if (data.size() > remaining) {
                m_exceededLimit = true;
            }
            m_samples.insert(m_samples.end(), data.begin(),
                             data.begin() + std::min(remaining, data.size()));
        });
    if (ec) {
        return std::unexpected(ec.message());
    }
    m_recording = true;
    return {};
}

std::expected<std::vector<std::int16_t>, std::string> RecordingService::stop()
{
    std::lock_guard lock(m_mutex);
    if (!m_recording) {
        return std::unexpected("not recording");
    }
    m_capture->stop();
    m_recording = false;
    std::lock_guard samplesLock(m_samplesMutex);
    if (m_exceededLimit) {
        m_samples.clear();
        return std::unexpected("recording exceeds 10 minutes");
    }
    return std::move(m_samples);
}

bool RecordingService::recording() const
{
    std::lock_guard lock(m_mutex);
    return m_recording;
}
} // namespace zenny::core
