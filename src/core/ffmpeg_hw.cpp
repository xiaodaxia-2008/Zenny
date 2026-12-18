#include "ffmpeg_hw.h"

#include <utility>

extern "C" {
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
}

namespace zenny::core
{
namespace
{
struct HwFormatState
{
    AVPixelFormat format = AV_PIX_FMT_NONE;
};

AVPixelFormat selectHardwareFormat(AVCodecContext *context,
                                   const AVPixelFormat *formats)
{
    const auto *state = static_cast<const HwFormatState *>(context->opaque);
    if (state && formats) {
        for (const AVPixelFormat *format = formats; *format != AV_PIX_FMT_NONE;
             ++format)
        {
            if (*format == state->format) {
                return *format;
            }
        }
    }
    return AV_PIX_FMT_NONE;
}

std::string avErrorString(int code)
{
    char buffer[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(code, buffer, sizeof(buffer));
    return buffer;
}

const AVCodecHWConfig *findHardwareConfig(const AVCodec *codec,
                                          AVHWDeviceType type)
{
    if (!codec) {
        return nullptr;
    }
    for (int i = 0;; ++i) {
        const AVCodecHWConfig *config = avcodec_get_hw_config(codec, i);
        if (!config) {
            break;
        }
        if (config->device_type == type &&
            (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) != 0)
        {
            return config;
        }
    }
    return nullptr;
}
} // namespace

HardwareVideoDecoder::HardwareVideoDecoder(
    HardwareVideoDecoder &&other) noexcept
    : context(other.context), pixelFormat(other.pixelFormat)
{
    other.context = nullptr;
    other.pixelFormat = AV_PIX_FMT_NONE;
}

HardwareVideoDecoder &
HardwareVideoDecoder::operator=(HardwareVideoDecoder &&other) noexcept
{
    if (this != &other) {
        reset();
        context = other.context;
        pixelFormat = other.pixelFormat;
        other.context = nullptr;
        other.pixelFormat = AV_PIX_FMT_NONE;
    }
    return *this;
}

HardwareVideoDecoder::~HardwareVideoDecoder()
{
    reset();
}

void HardwareVideoDecoder::reset()
{
    if (context) {
        delete static_cast<HwFormatState *>(context->opaque);
        context->opaque = nullptr;
        avcodec_free_context(&context);
    }
    pixelFormat = AV_PIX_FMT_NONE;
}

std::expected<HardwareVideoDecoder, std::string>
openHardwareVideoDecoder(const AVCodecParameters *parameters)
{
    if (!parameters) {
        return std::unexpected("missing video codec parameters");
    }
    const AVCodec *codec = avcodec_find_decoder(parameters->codec_id);
    if (!codec) {
        return std::unexpected("video decoder is not available");
    }
    static constexpr AVHWDeviceType candidates[] = {
        AV_HWDEVICE_TYPE_D3D11VA,      AV_HWDEVICE_TYPE_DXVA2,
        AV_HWDEVICE_TYPE_VIDEOTOOLBOX, AV_HWDEVICE_TYPE_VAAPI,
        AV_HWDEVICE_TYPE_VDPAU,        AV_HWDEVICE_TYPE_CUDA,
        AV_HWDEVICE_TYPE_QSV,
    };
    for (const AVHWDeviceType type : candidates) {
        const AVCodecHWConfig *config = findHardwareConfig(codec, type);
        if (!config) {
            continue;
        }
        AVBufferRef *device = nullptr;
        if (av_hwdevice_ctx_create(&device, type, nullptr, nullptr, 0) < 0 ||
            !device)
        {
            if (device) {
                av_buffer_unref(&device);
            }
            continue;
        }
        AVCodecContext *context = avcodec_alloc_context3(codec);
        if (!context) {
            av_buffer_unref(&device);
            continue;
        }
        auto *state = new HwFormatState{config->pix_fmt};
        context->opaque = state;
        context->get_format = &selectHardwareFormat;
        if (avcodec_parameters_to_context(context, parameters) < 0 ||
            (context->hw_device_ctx = av_buffer_ref(device)) == nullptr ||
            avcodec_open2(context, codec, nullptr) < 0)
        {
            context->opaque = nullptr;
            delete state;
            avcodec_free_context(&context);
            av_buffer_unref(&device);
            continue;
        }
        av_buffer_unref(&device);
        HardwareVideoDecoder result;
        result.context = context;
        result.pixelFormat = config->pix_fmt;
        return result;
    }
    return std::unexpected("no hardware video decoder is available");
}
} // namespace zenny::core
