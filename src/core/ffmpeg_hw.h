#pragma once

#include <expected>
#include <string>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/pixfmt.h>
}

namespace zenny::core
{
// A hardware-accelerated video decoder opened with the best device available
// on the current platform. Construction/deletion happens through the
// unique_ptr returned by openHardwareVideoDecoder.
struct HardwareVideoDecoder
{
    AVCodecContext *context = nullptr;
    AVPixelFormat pixelFormat = AV_PIX_FMT_NONE;

    HardwareVideoDecoder() = default;
    HardwareVideoDecoder(const HardwareVideoDecoder &) = delete;
    HardwareVideoDecoder &operator=(const HardwareVideoDecoder &) = delete;
    HardwareVideoDecoder(HardwareVideoDecoder &&other) noexcept;
    HardwareVideoDecoder &operator=(HardwareVideoDecoder &&other) noexcept;
    ~HardwareVideoDecoder();

    void reset();
};

// Tries D3D11VA / DXVA2 / VideoToolbox / VAAPI / VDPAU / CUDA / QSV in order
// and opens the first one supported by both FFmpeg and the system. The caller
// falls back to a software decoder when this returns an error.
std::expected<HardwareVideoDecoder, std::string>
openHardwareVideoDecoder(const AVCodecParameters *parameters);
} // namespace zenny::core
