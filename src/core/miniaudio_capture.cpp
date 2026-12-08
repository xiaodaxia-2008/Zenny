#include "miniaudio_capture.h"
#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>
#include <utility>

namespace zenny::core
{
struct MiniaudioCapture::Impl
{
    ma_device device{};
    Samples callback;
    bool initialized = false;

    static void onAudio(ma_device *device, void *, const void *input,
                        ma_uint32 frames)
    {
        auto *self = static_cast<Impl *>(device->pUserData);
        if (input && self->callback) {
            self->callback(
                {static_cast<const std::int16_t *>(input),
                 static_cast<std::size_t>(frames) * device->capture.channels});
        }
    }
};

MiniaudioCapture::MiniaudioCapture() : m_impl(std::make_unique<Impl>())
{
}

MiniaudioCapture::~MiniaudioCapture()
{
    stop();
}

std::error_code MiniaudioCapture::start(int sampleRate, int channels,
                                        Samples samples)
{
    if (sampleRate <= 0 || channels <= 0 || !samples) {
        return std::make_error_code(std::errc::invalid_argument);
    }
    stop();
    auto config = ma_device_config_init(ma_device_type_capture);
    config.capture.format = ma_format_s16;
    config.capture.channels = static_cast<ma_uint32>(channels);
    config.sampleRate = static_cast<ma_uint32>(sampleRate);
    config.dataCallback = Impl::onAudio;
    config.pUserData = m_impl.get();
    m_impl->callback = std::move(samples);
    if (ma_device_init(nullptr, &config, &m_impl->device) != MA_SUCCESS) {
        m_impl->callback = {};
        return std::make_error_code(std::errc::io_error);
    }
    m_impl->initialized = true;
    if (ma_device_start(&m_impl->device) != MA_SUCCESS) {
        stop();
        return std::make_error_code(std::errc::io_error);
    }
    return {};
}

void MiniaudioCapture::stop()
{
    if (m_impl->initialized) {
        ma_device_uninit(&m_impl->device);
        m_impl->initialized = false;
    }
    m_impl->callback = {};
}
} // namespace zenny::core
