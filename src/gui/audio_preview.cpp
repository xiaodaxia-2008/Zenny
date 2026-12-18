#include "audio_preview.h"

#include <miniaudio.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace zenny::gui
{
namespace
{
struct DeletedRange
{
    std::int64_t start = 0;
    std::int64_t end = 0;
};
} // namespace

struct AudioPreview::Impl
{
    std::vector<std::int16_t> samples;
    int sampleRate = 48000;
    int channels = 2;
    ma_device device{};
    bool deviceInitialized = false;
    std::atomic<std::int64_t> cursor{0};
    std::atomic<bool> isPlaying{false};
    std::vector<DeletedRange> deletedRanges;

    std::int64_t totalFrames() const
    {
        return channels > 0
                   ? static_cast<std::int64_t>(samples.size()) / channels
                   : 0;
    }

    std::int64_t skipDeleted(std::int64_t frame) const
    {
        for (const auto &range : deletedRanges) {
            if (frame >= range.start && frame < range.end) {
                return range.end;
            }
        }
        return frame;
    }

    std::int64_t nextDeletedStart(std::int64_t frame) const
    {
        std::int64_t next = -1;
        for (const auto &range : deletedRanges) {
            if (range.start > frame && (next < 0 || range.start < next)) {
                next = range.start;
            }
        }
        return next;
    }

    static void onAudio(ma_device *device, void *output, const void *,
                        ma_uint32 frameCount)
    {
        auto *self = static_cast<Impl *>(device->pUserData);
        auto *out = static_cast<std::int16_t *>(output);
        if (!self || !out || !self->isPlaying.load(std::memory_order_relaxed)) {
            if (out) {
                std::memset(out, 0,
                            static_cast<std::size_t>(frameCount) *
                                device->playback.channels *
                                sizeof(std::int16_t));
            }
            return;
        }
        const int channels = device->playback.channels;
        const std::int64_t total = self->totalFrames();
        std::int64_t cursor = self->cursor.load(std::memory_order_relaxed);
        ma_uint32 written = 0;
        while (written < frameCount) {
            cursor = self->skipDeleted(cursor);
            if (cursor >= total) {
                break;
            }
            std::int64_t chunk =
                std::min<std::int64_t>(frameCount - written, total - cursor);
            const std::int64_t deletedStart = self->nextDeletedStart(cursor);
            if (deletedStart >= 0 && cursor + chunk > deletedStart) {
                chunk = deletedStart - cursor;
            }
            if (chunk <= 0) {
                cursor = self->skipDeleted(cursor);
                continue;
            }
            std::memcpy(out + static_cast<std::size_t>(written) * channels,
                        self->samples.data() +
                            static_cast<std::size_t>(cursor) * channels,
                        static_cast<std::size_t>(chunk) * channels *
                            sizeof(std::int16_t));
            cursor += chunk;
            written += static_cast<ma_uint32>(chunk);
        }
        if (written < frameCount) {
            std::memset(out + static_cast<std::size_t>(written) * channels, 0,
                        static_cast<std::size_t>(frameCount - written) *
                            channels * sizeof(std::int16_t));
        }
        self->cursor.store(cursor, std::memory_order_relaxed);
    }

    void uninitDevice()
    {
        if (deviceInitialized) {
            ma_device_uninit(&device);
            deviceInitialized = false;
        }
    }
};

AudioPreview::AudioPreview() : m_impl(std::make_unique<Impl>())
{
}

AudioPreview::~AudioPreview()
{
    stop();
    m_impl->uninitDevice();
}

void AudioPreview::setAudio(core::AudioPcm pcm)
{
    stop();
    m_impl->uninitDevice();
    m_impl->samples = std::move(pcm.samples);
    m_impl->sampleRate = pcm.sampleRate > 0 ? pcm.sampleRate : 48000;
    m_impl->channels = std::max(1, pcm.channels);
    m_impl->cursor.store(0);
    m_impl->deletedRanges.clear();
    if (m_impl->samples.empty()) {
        return;
    }
    ma_device_config config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_s16;
    config.playback.channels = static_cast<ma_uint32>(m_impl->channels);
    config.sampleRate = static_cast<ma_uint32>(m_impl->sampleRate);
    config.dataCallback = &Impl::onAudio;
    config.pUserData = m_impl.get();
    if (ma_device_init(nullptr, &config, &m_impl->device) == MA_SUCCESS) {
        m_impl->deviceInitialized = true;
    }
    else {
        spdlog::warn("[editor] preview audio output device unavailable");
    }
}

bool AudioPreview::hasAudio() const
{
    return m_impl->deviceInitialized && !m_impl->samples.empty();
}

void AudioPreview::start(double fromMs,
                         const std::vector<core::VideoSegment> &segments)
{
    if (!hasAudio()) {
        return;
    }
    stop();
    m_impl->deletedRanges.clear();
    for (const auto &segment : segments) {
        if (!segment.deleted) {
            continue;
        }
        const auto start = static_cast<std::int64_t>(std::llround(
            std::max(0.0, segment.startMs) * m_impl->sampleRate / 1000.0));
        const auto end = static_cast<std::int64_t>(std::llround(
            std::max(0.0, segment.endMs) * m_impl->sampleRate / 1000.0));
        if (end > start) {
            m_impl->deletedRanges.push_back(DeletedRange{start, end});
        }
    }
    const auto frame = static_cast<std::int64_t>(
        std::llround(std::max(0.0, fromMs) * m_impl->sampleRate / 1000.0));
    m_impl->cursor.store(
        std::min(m_impl->skipDeleted(frame), m_impl->totalFrames()));
    m_impl->isPlaying.store(true);
    if (ma_device_start(&m_impl->device) != MA_SUCCESS) {
        m_impl->isPlaying.store(false);
    }
}

void AudioPreview::stop()
{
    if (m_impl->deviceInitialized) {
        ma_device_stop(&m_impl->device);
    }
    m_impl->isPlaying.store(false);
}

bool AudioPreview::playing() const
{
    return m_impl->isPlaying.load();
}

bool AudioPreview::finished() const
{
    return m_impl->cursor.load() >= m_impl->totalFrames();
}

double AudioPreview::positionMs() const
{
    return static_cast<double>(m_impl->cursor.load()) * 1000.0 /
           static_cast<double>(std::max(1, m_impl->sampleRate));
}
} // namespace zenny::gui
