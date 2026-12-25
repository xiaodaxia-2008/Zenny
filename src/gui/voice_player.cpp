#include "voice_player.h"

#include "../core/wav_decoder.h"

#include <miniaudio.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

namespace zenny::gui
{
struct VoicePcmPlayer::Impl
{
    std::mutex mutex;
    std::vector<std::int16_t> samples;
    int sampleRate = 24000;
    int channels = 1;
    ma_device device{};
    bool deviceInitialized = false;
    std::atomic<std::size_t> cursorFrame{0};
    std::atomic<bool> playing{false};
    std::atomic<bool> finished{false};

    static void dataCallback(ma_device *device, void *output, const void *,
                             ma_uint32 frameCount)
    {
        auto *self = static_cast<Impl *>(device->pUserData);
        auto *out = static_cast<std::int16_t *>(output);
        if (!self || !out) {
            return;
        }
        const int ch = static_cast<int>(device->playback.channels);
        const std::size_t totalOut =
            static_cast<std::size_t>(frameCount) * static_cast<std::size_t>(ch);
        if (!self->playing.load(std::memory_order_relaxed)) {
            std::memset(out, 0, totalOut * sizeof(std::int16_t));
            return;
        }
        const std::size_t totalFrames =
            ch > 0 ? self->samples.size() / static_cast<std::size_t>(ch) : 0;
        const std::size_t cur =
            self->cursorFrame.load(std::memory_order_relaxed);
        if (cur >= totalFrames) {
            std::memset(out, 0, totalOut * sizeof(std::int16_t));
            self->playing.store(false, std::memory_order_relaxed);
            self->finished.store(true, std::memory_order_relaxed);
            return;
        }
        const std::size_t available = totalFrames - cur;
        const std::size_t copyFrames =
            std::min(static_cast<std::size_t>(frameCount), available);
        std::memcpy(
            out, self->samples.data() + cur * static_cast<std::size_t>(ch),
            copyFrames * static_cast<std::size_t>(ch) * sizeof(std::int16_t));
        if (copyFrames < static_cast<std::size_t>(frameCount)) {
            std::memset(out + copyFrames * static_cast<std::size_t>(ch), 0,
                        (static_cast<std::size_t>(frameCount) - copyFrames) *
                            static_cast<std::size_t>(ch) *
                            sizeof(std::int16_t));
            self->playing.store(false, std::memory_order_relaxed);
            self->finished.store(true, std::memory_order_relaxed);
        }
        self->cursorFrame.store(cur + copyFrames, std::memory_order_relaxed);
    }

    void teardownDevice()
    {
        playing.store(false, std::memory_order_relaxed);
        if (deviceInitialized) {
            ma_device_uninit(&device);
            deviceInitialized = false;
        }
    }
};

VoicePcmPlayer::VoicePcmPlayer() : m_impl(std::make_unique<Impl>())
{
}

VoicePcmPlayer::~VoicePcmPlayer()
{
    stop();
}

std::expected<void, std::string>
VoicePcmPlayer::playWav(std::span<const std::uint8_t> wavBytes)
{
    auto decoded = core::decodePcm16Wav(wavBytes);
    if (!decoded) {
        return std::unexpected(decoded.error());
    }
    if (decoded->samples.empty() || decoded->sampleRate <= 0 ||
        decoded->channels <= 0)
    {
        return std::unexpected("decoded WAV audio is empty");
    }

    std::lock_guard lock(m_impl->mutex);
    m_impl->teardownDevice();
    m_impl->sampleRate = decoded->sampleRate;
    m_impl->channels = decoded->channels;
    const std::size_t sampleCount =
        decoded->samples.size() / sizeof(std::int16_t);
    m_impl->samples.resize(sampleCount);
    std::memcpy(m_impl->samples.data(), decoded->samples.data(),
                sampleCount * sizeof(std::int16_t));
    m_impl->cursorFrame.store(0, std::memory_order_relaxed);
    m_impl->finished.store(false, std::memory_order_relaxed);

    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_s16;
    cfg.playback.channels = static_cast<ma_uint32>(m_impl->channels);
    cfg.sampleRate = static_cast<ma_uint32>(m_impl->sampleRate);
    cfg.dataCallback = &Impl::dataCallback;
    cfg.pUserData = m_impl.get();

    if (ma_device_init(nullptr, &cfg, &m_impl->device) != MA_SUCCESS) {
        return std::unexpected("failed to initialize audio playback device");
    }
    m_impl->deviceInitialized = true;
    m_impl->playing.store(true, std::memory_order_relaxed);
    if (ma_device_start(&m_impl->device) != MA_SUCCESS) {
        m_impl->teardownDevice();
        return std::unexpected("failed to start audio playback device");
    }
    return {};
}

void VoicePcmPlayer::stop()
{
    if (!m_impl) {
        return;
    }
    std::lock_guard lock(m_impl->mutex);
    m_impl->teardownDevice();
    m_impl->finished.store(false, std::memory_order_relaxed);
}

bool VoicePcmPlayer::isPlaying() const
{
    return m_impl && m_impl->playing.load(std::memory_order_relaxed);
}

bool VoicePcmPlayer::isFinished() const
{
    return m_impl && m_impl->finished.load(std::memory_order_relaxed);
}
} // namespace zenny::gui
