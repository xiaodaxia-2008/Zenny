#include "ffmpeg_hw.h"
#include "subtitle_rasterizer.h"
#include "video_editor.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/display.h>
#include <libavutil/error.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

namespace zenny::core
{
namespace
{
std::string avError(int code)
{
    char buffer[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(code, buffer, sizeof(buffer));
    return buffer;
}

std::string pathUtf8(const std::filesystem::path &path)
{
    const auto text = path.u8string();
    return {reinterpret_cast<const char *>(text.data()), text.size()};
}

struct FormatDeleter
{
    void operator()(AVFormatContext *value) const
    {
        if (value) {
            avformat_close_input(&value);
        }
    }
};

struct CodecDeleter
{
    void operator()(AVCodecContext *value) const
    {
        if (value) {
            avcodec_free_context(&value);
        }
    }
};

struct FrameDeleter
{
    void operator()(AVFrame *value) const
    {
        if (value) {
            av_frame_free(&value);
        }
    }
};

struct PacketDeleter
{
    void operator()(AVPacket *value) const
    {
        if (value) {
            av_packet_free(&value);
        }
    }
};

struct SwsDeleter
{
    void operator()(SwsContext *value) const
    {
        if (value) {
            sws_freeContext(value);
        }
    }
};

struct SwrDeleter
{
    void operator()(SwrContext *value) const
    {
        if (value) {
            swr_free(&value);
        }
    }
};

using FormatPtr = std::unique_ptr<AVFormatContext, FormatDeleter>;
using CodecPtr = std::unique_ptr<AVCodecContext, CodecDeleter>;
using FramePtr = std::unique_ptr<AVFrame, FrameDeleter>;
using PacketPtr = std::unique_ptr<AVPacket, PacketDeleter>;
using SwsPtr = std::unique_ptr<SwsContext, SwsDeleter>;
using SwrPtr = std::unique_ptr<SwrContext, SwrDeleter>;

std::expected<FormatPtr, std::string>
openFileInput(const std::filesystem::path &path)
{
    AVFormatContext *format = nullptr;
    const std::string name = pathUtf8(path);
    const int status =
        avformat_open_input(&format, name.c_str(), nullptr, nullptr);
    if (status < 0 || !format) {
        return std::unexpected("cannot open video file: " + avError(status));
    }
    if (avformat_find_stream_info(format, nullptr) < 0) {
        avformat_close_input(&format);
        return std::unexpected("cannot read video stream information");
    }
    return FormatPtr(format);
}

struct VideoDecoder
{
    HardwareVideoDecoder hardware;
    CodecPtr software;
    bool isHardware = false;

    AVCodecContext *context() const
    {
        return isHardware ? hardware.context : software.get();
    }
};

std::expected<std::unique_ptr<VideoDecoder>, std::string>
openVideoDecoder(const AVCodecParameters *parameters, bool allowHardware)
{
    auto decoder = std::make_unique<VideoDecoder>();
    if (allowHardware) {
        auto hw = openHardwareVideoDecoder(parameters);
        if (hw) {
            decoder->hardware = std::move(*hw);
            decoder->isHardware = true;
            return decoder;
        }
    }
    const AVCodec *codec = avcodec_find_decoder(parameters->codec_id);
    if (!codec) {
        return std::unexpected("video decoder is not available");
    }
    AVCodecContext *context = avcodec_alloc_context3(codec);
    if (!context) {
        return std::unexpected("cannot allocate video decoder");
    }
    if (avcodec_parameters_to_context(context, parameters) < 0 ||
        avcodec_open2(context, codec, nullptr) < 0)
    {
        avcodec_free_context(&context);
        return std::unexpected("cannot open video decoder");
    }
    decoder->software.reset(context);
    decoder->isHardware = false;
    return decoder;
}

PreviewColorSpace colorSpaceFrom(AVColorSpace space, int height)
{
    switch (space) {
    case AVCOL_SPC_BT470BG:
    case AVCOL_SPC_SMPTE170M:
        return PreviewColorSpace::Bt601;
    case AVCOL_SPC_BT2020_NCL:
    case AVCOL_SPC_BT2020_CL:
        return PreviewColorSpace::Bt2020;
    case AVCOL_SPC_BT709:
        return PreviewColorSpace::Bt709;
    default:
        return height >= 720 ? PreviewColorSpace::Bt709
                             : PreviewColorSpace::Bt601;
    }
}

int displayRotationDegrees(AVStream *stream)
{
    if (!stream) {
        return 0;
    }
    const AVPacketSideData *sideData = av_packet_side_data_get(
        stream->codecpar->coded_side_data, stream->codecpar->nb_coded_side_data,
        AV_PKT_DATA_DISPLAYMATRIX);
    if (!sideData || !sideData->data ||
        sideData->size < sizeof(std::int32_t) * 9)
    {
        return 0;
    }
    const double degrees = av_display_rotation_get(
        reinterpret_cast<const std::int32_t *>(sideData->data));
    if (!std::isfinite(degrees)) {
        return 0;
    }
    int rotation = static_cast<int>(std::lround(-degrees)) % 360;
    if (rotation < 0) {
        rotation += 360;
    }
    if (rotation != 90 && rotation != 180 && rotation != 270) {
        return 0;
    }
    return rotation;
}

class VideoReader
{
public:
    FormatPtr format;
    std::unique_ptr<VideoDecoder> decoder;
    int streamIndex = -1;
    PacketPtr packet;
    bool draining = false;
    bool eof = false;
    int rotation = 0;
    PreviewColorSpace colorSpace = PreviewColorSpace::Bt709;
    bool fullRange = false;
    double frameDurationMs = 33.333;
    double fallbackMs = 0.0;

    ~VideoReader() = default;

    std::expected<void, std::string> seek(double timeMs)
    {
        AVStream *stream = format->streams[streamIndex];
        const std::int64_t timestamp = av_rescale_q(
            static_cast<std::int64_t>(std::max(0.0, timeMs) * 1000.0),
            AVRational{1, 1000000}, stream->time_base);
        if (av_seek_frame(format.get(), streamIndex, timestamp,
                          AVSEEK_FLAG_BACKWARD) < 0)
        {
            return std::unexpected("cannot seek video");
        }
        avcodec_flush_buffers(decoder->context());
        av_packet_unref(packet.get());
        draining = false;
        eof = false;
        fallbackMs = std::max(0.0, timeMs);
        return {};
    }

    bool switchToSoftwareDecoder()
    {
        if (!decoder || !decoder->isHardware) {
            return false;
        }
        AVCodecParameters *parameters = format->streams[streamIndex]->codecpar;
        auto software = openVideoDecoder(parameters, false);
        if (!software) {
            return false;
        }
        decoder = std::move(*software);
        return true;
    }

    // Returns false at end of stream. The frame timestamp is written to timeMs.
    std::expected<bool, std::string> readFrame(AVFrame *out, double &timeMs)
    {
        bool triedSoftwareFallback = false;
        AVStream *stream = format->streams[streamIndex];
        while (true) {
            AVCodecContext *ctx = decoder->context();
            const int status = avcodec_receive_frame(ctx, out);
            if (status == 0) {
                const std::int64_t pts =
                    out->best_effort_timestamp != AV_NOPTS_VALUE
                        ? out->best_effort_timestamp
                        : out->pts;
                if (pts != AV_NOPTS_VALUE) {
                    timeMs = static_cast<double>(pts) *
                             av_q2d(stream->time_base) * 1000.0;
                }
                else {
                    timeMs = fallbackMs;
                }
                if (out->duration > 0) {
                    frameDurationMs = static_cast<double>(out->duration) *
                                      av_q2d(stream->time_base) * 1000.0;
                }
                else if (frameDurationMs <= 0.0) {
                    frameDurationMs = 33.333;
                }
                fallbackMs = timeMs + frameDurationMs;
                return true;
            }
            if (status == AVERROR_EOF) {
                eof = true;
                return false;
            }
            if (status != AVERROR(EAGAIN)) {
                if (!triedSoftwareFallback && decoder->isHardware) {
                    triedSoftwareFallback = true;
                    const double resumeMs = fallbackMs;
                    if (switchToSoftwareDecoder() && seek(resumeMs)) {
                        continue;
                    }
                }
                return std::unexpected("cannot decode video frame: " +
                                       avError(status));
            }
            if (draining) {
                eof = true;
                return false;
            }
            bool sent = false;
            while (!sent) {
                const int read = av_read_frame(format.get(), packet.get());
                if (read == AVERROR_EOF) {
                    avcodec_send_packet(decoder->context(), nullptr);
                    draining = true;
                    sent = true;
                    break;
                }
                if (read < 0) {
                    return std::unexpected("cannot read video packet: " +
                                           avError(read));
                }
                if (packet->stream_index != streamIndex) {
                    av_packet_unref(packet.get());
                    continue;
                }
                const int send =
                    avcodec_send_packet(decoder->context(), packet.get());
                av_packet_unref(packet.get());
                if (send < 0 && send != AVERROR(EAGAIN)) {
                    if (!triedSoftwareFallback && decoder->isHardware) {
                        triedSoftwareFallback = true;
                        const double resumeMs = fallbackMs;
                        if (switchToSoftwareDecoder() && seek(resumeMs)) {
                            sent = true;
                            break;
                        }
                    }
                    return std::unexpected("cannot send video packet: " +
                                           avError(send));
                }
                sent = true;
            }
        }
    }

    std::expected<FramePtr, std::string> toSystemFrame(AVFrame *source)
    {
        if (!source->hw_frames_ctx) {
            return FramePtr(av_frame_clone(source));
        }
        FramePtr converted(av_frame_alloc());
        if (!converted) {
            return std::unexpected(
                "cannot allocate frame for hardware transfer");
        }
        const int status = av_hwframe_transfer_data(converted.get(), source, 0);
        if (status < 0) {
            return std::unexpected("cannot transfer hardware video frame: " +
                                   avError(status));
        }
        converted->best_effort_timestamp = source->best_effort_timestamp;
        converted->pts = source->pts;
        converted->duration = source->duration;
        return converted;
    }
};

std::expected<std::unique_ptr<VideoReader>, std::string>
openVideoReader(const std::filesystem::path &path, bool allowHardware)
{
    auto format = openFileInput(path);
    if (!format) {
        return std::unexpected(format.error());
    }
    const int streamIndex = av_find_best_stream(
        format->get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (streamIndex < 0) {
        return std::unexpected("video stream not found");
    }
    AVStream *stream = format->get()->streams[streamIndex];
    auto decoder = openVideoDecoder(stream->codecpar, allowHardware);
    if (!decoder) {
        return std::unexpected(decoder.error());
    }
    auto reader = std::make_unique<VideoReader>();
    reader->format = std::move(*format);
    reader->streamIndex = streamIndex;
    reader->decoder = std::move(*decoder);
    reader->packet.reset(av_packet_alloc());
    if (!reader->packet) {
        return std::unexpected("cannot allocate video packet");
    }
    reader->rotation = displayRotationDegrees(stream);
    reader->colorSpace =
        colorSpaceFrom(stream->codecpar->color_space, stream->codecpar->height);
    reader->fullRange = stream->codecpar->color_range == AVCOL_RANGE_JPEG;
    AVRational rate = stream->avg_frame_rate;
    if (rate.num <= 0 || rate.den <= 0) {
        rate = stream->r_frame_rate;
    }
    if (rate.num > 0 && rate.den > 0) {
        reader->frameDurationMs = 1000.0 * rate.den / rate.num;
    }
    return reader;
}

PreviewPixelFormat previewFormatFor(AVPixelFormat format)
{
    if (format == AV_PIX_FMT_NV12) {
        return PreviewPixelFormat::Nv12;
    }
    if (format == AV_PIX_FMT_YUV420P) {
        return PreviewPixelFormat::Yuv420p;
    }
    return PreviewPixelFormat::Rgba;
}

std::expected<VideoPreviewFrame, std::string>
makePreviewYuv(const AVFrame *frame, double timeMs, int rotation,
               PreviewColorSpace colorSpace, bool fullRange)
{
    if (!frame || frame->width <= 0 || frame->height <= 0) {
        return std::unexpected("invalid decoded video frame");
    }
    VideoPreviewFrame result;
    result.width = frame->width;
    result.height = frame->height;
    result.timestampMs = timeMs;
    result.rotation = rotation;
    result.colorSpace = colorSpace;
    result.fullRange = fullRange;

    FramePtr converted;
    AVFrame *source = const_cast<AVFrame *>(frame);
    if (source->hw_frames_ctx) {
        converted.reset(av_frame_alloc());
        if (!converted) {
            return std::unexpected("cannot allocate transferred frame");
        }
        if (av_hwframe_transfer_data(converted.get(), source, 0) < 0) {
            return std::unexpected("cannot transfer hardware frame");
        }
        source = converted.get();
    }
    const PreviewPixelFormat pixelFormat =
        previewFormatFor(static_cast<AVPixelFormat>(source->format));
    if (pixelFormat == PreviewPixelFormat::Nv12 ||
        pixelFormat == PreviewPixelFormat::Yuv420p)
    {
        result.format = pixelFormat;
        const int w = source->width;
        const int h = source->height;
        result.yStride = w;
        result.y.resize(static_cast<std::size_t>(w) * h);
        for (int row = 0; row < h; ++row) {
            std::memcpy(result.y.data() + static_cast<std::size_t>(row) * w,
                        source->data[0] +
                            static_cast<std::size_t>(row) * source->linesize[0],
                        static_cast<std::size_t>(w));
        }
        if (pixelFormat == PreviewPixelFormat::Nv12) {
            result.uStride = w;
            result.u.resize(static_cast<std::size_t>(w) * (h / 2));
            for (int row = 0; row < h / 2; ++row) {
                std::memcpy(result.u.data() + static_cast<std::size_t>(row) * w,
                            source->data[1] + static_cast<std::size_t>(row) *
                                                  source->linesize[1],
                            static_cast<std::size_t>(w));
            }
        }
        else {
            const int cw = (w + 1) / 2;
            const int ch = (h + 1) / 2;
            result.uStride = cw;
            result.vStride = cw;
            result.u.resize(static_cast<std::size_t>(cw) * ch);
            result.v.resize(static_cast<std::size_t>(cw) * ch);
            for (int row = 0; row < ch; ++row) {
                std::memcpy(result.u.data() +
                                static_cast<std::size_t>(row) * cw,
                            source->data[1] + static_cast<std::size_t>(row) *
                                                  source->linesize[1],
                            static_cast<std::size_t>(cw));
                std::memcpy(result.v.data() +
                                static_cast<std::size_t>(row) * cw,
                            source->data[2] + static_cast<std::size_t>(row) *
                                                  source->linesize[2],
                            static_cast<std::size_t>(cw));
            }
        }
        return result;
    }
    // Other pixel formats (10-bit, RGB, ...) are normalized to NV12.
    SwsPtr sws(sws_getContext(source->width, source->height,
                              static_cast<AVPixelFormat>(source->format),
                              source->width, source->height, AV_PIX_FMT_NV12,
                              SWS_BILINEAR, nullptr, nullptr, nullptr));
    if (!sws) {
        return std::unexpected("cannot convert preview pixel format");
    }
    result.format = PreviewPixelFormat::Nv12;
    const int w = source->width;
    const int h = source->height;
    result.yStride = w;
    result.uStride = w;
    result.y.resize(static_cast<std::size_t>(w) * h);
    result.u.resize(static_cast<std::size_t>(w) * (h / 2));
    std::uint8_t *planes[4] = {result.y.data(), result.u.data(), nullptr,
                               nullptr};
    int linesizes[4] = {w, w, 0, 0};
    const int scaled = sws_scale(sws.get(), source->data, source->linesize, 0,
                                 h, planes, linesizes);
    if (scaled <= 0) {
        return std::unexpected("cannot convert preview frame");
    }
    return result;
}

std::expected<VideoPreviewFrame, std::string>
makePreviewRgba(const VideoPreviewFrame &yuv, int maxWidth, int maxHeight)
{
    if (yuv.width <= 0 || yuv.height <= 0 ||
        (yuv.format == PreviewPixelFormat::Rgba))
    {
        return std::unexpected("preview frame has no YUV data");
    }
    const bool swap = yuv.rotation == 90 || yuv.rotation == 270;
    const double displayWidth = swap ? yuv.height : yuv.width;
    const double displayHeight = swap ? yuv.width : yuv.height;
    double scale = 1.0;
    if (maxWidth > 0) {
        scale = std::min(scale, maxWidth / displayWidth);
    }
    if (maxHeight > 0) {
        scale = std::min(scale, maxHeight / displayHeight);
    }
    scale = std::clamp(scale, 0.01, 1.0);
    const int scaledDisplayW =
        std::max(1, static_cast<int>(std::lround(displayWidth * scale)));
    const int scaledDisplayH =
        std::max(1, static_cast<int>(std::lround(displayHeight * scale)));
    const int unrotatedW = swap ? scaledDisplayH : scaledDisplayW;
    const int unrotatedH = swap ? scaledDisplayW : scaledDisplayH;

    AVFrame source{};
    source.width = yuv.width;
    source.height = yuv.height;
    source.data[0] = const_cast<std::uint8_t *>(yuv.y.data());
    source.linesize[0] = yuv.yStride > 0 ? yuv.yStride : yuv.width;
    source.data[1] = const_cast<std::uint8_t *>(yuv.u.data());
    source.linesize[1] =
        yuv.uStride > 0
            ? yuv.uStride
            : (yuv.format == PreviewPixelFormat::Nv12 ? yuv.width
                                                      : (yuv.width + 1) / 2);
    if (yuv.format == PreviewPixelFormat::Yuv420p) {
        source.data[2] = const_cast<std::uint8_t *>(yuv.v.data());
        source.linesize[2] =
            yuv.vStride > 0 ? yuv.vStride : (yuv.width + 1) / 2;
        source.format = AV_PIX_FMT_YUV420P;
    }
    else {
        source.format = AV_PIX_FMT_NV12;
    }
    SwsPtr sws(sws_getContext(yuv.width, yuv.height,
                              static_cast<AVPixelFormat>(source.format),
                              unrotatedW, unrotatedH, AV_PIX_FMT_RGBA,
                              SWS_BILINEAR, nullptr, nullptr, nullptr));
    if (!sws) {
        return std::unexpected("cannot create preview swscale context");
    }
    std::vector<std::uint8_t> intermediate(
        static_cast<std::size_t>(unrotatedW) * unrotatedH * 4);
    std::uint8_t *destination[4] = {intermediate.data(), nullptr, nullptr,
                                    nullptr};
    const int destinationLinesizes[4] = {unrotatedW * 4, 0, 0, 0};
    if (sws_scale(sws.get(), source.data, source.linesize, 0, yuv.height,
                  destination, destinationLinesizes) <= 0)
    {
        return std::unexpected("cannot convert preview frame to RGBA");
    }
    const int finalW = swap ? unrotatedH : unrotatedW;
    const int finalH = swap ? unrotatedW : unrotatedH;
    VideoPreviewFrame result;
    result.width = yuv.width;
    result.height = yuv.height;
    result.timestampMs = yuv.timestampMs;
    result.rotation = yuv.rotation;
    result.colorSpace = yuv.colorSpace;
    result.fullRange = yuv.fullRange;
    result.format = PreviewPixelFormat::Rgba;
    result.rgbaWidth = finalW;
    result.rgbaHeight = finalH;
    result.rgba.resize(static_cast<std::size_t>(finalW) * finalH * 4);
    const auto copyPixel = [&](int srcX, int srcY, int dstX, int dstY) {
        const auto *src =
            intermediate.data() + (static_cast<std::size_t>(srcY) * unrotatedW +
                                   static_cast<std::size_t>(srcX)) *
                                      4;
        auto *dst =
            result.rgba.data() + (static_cast<std::size_t>(dstY) * finalW +
                                  static_cast<std::size_t>(dstX)) *
                                     4;
        std::memcpy(dst, src, 4);
    };
    if (yuv.rotation == 90) {
        // 90 clockwise: source top-left goes to destination top-right.
        for (int y = 0; y < unrotatedH; ++y) {
            for (int x = 0; x < unrotatedW; ++x) {
                copyPixel(x, y, unrotatedH - 1 - y, x);
            }
        }
    }
    else if (yuv.rotation == 180) {
        for (int y = 0; y < unrotatedH; ++y) {
            for (int x = 0; x < unrotatedW; ++x) {
                copyPixel(x, y, unrotatedW - 1 - x, unrotatedH - 1 - y);
            }
        }
    }
    else if (yuv.rotation == 270) {
        for (int y = 0; y < unrotatedH; ++y) {
            for (int x = 0; x < unrotatedW; ++x) {
                copyPixel(x, y, y, unrotatedW - 1 - x);
            }
        }
    }
    else {
        std::memcpy(result.rgba.data(), intermediate.data(),
                    result.rgba.size());
    }
    return result;
}

class FfmpegVideoPreview final : public VideoPreview
{
public:
    std::expected<void, std::string>
    initialize(const std::filesystem::path &path)
    {
        auto created = openVideoReader(path, true);
        if (!created) {
            return std::unexpected(created.error());
        }
        m_reader = std::move(*created);
        m_lastRequestedMs = -1.0;
        return {};
    }

    std::expected<VideoPreviewFrame, std::string> yuvAt(double timeMs) override
    {
        if (!m_reader) {
            return std::unexpected("preview is not initialized");
        }
        timeMs = std::max(0.0, timeMs);
        if (m_hasCache && timeMs >= m_cache.timestampMs - 0.5 &&
            timeMs < m_cache.timestampMs +
                         std::max(1.0, m_reader->frameDurationMs) - 0.5)
        {
            return m_cache;
        }
        const bool forward = m_hasCache && timeMs > m_cache.timestampMs &&
                             timeMs - m_cache.timestampMs <= 2000.0;
        if (!forward) {
            auto seek = m_reader->seek(timeMs);
            if (!seek) {
                return std::unexpected(seek.error());
            }
            m_hasCache = false;
        }
        FramePtr held;
        double frameMs = timeMs;
        bool haveFrame = false;
        while (true) {
            FramePtr frame(av_frame_alloc());
            if (!frame) {
                return std::unexpected("cannot allocate preview frame");
            }
            auto read = m_reader->readFrame(frame.get(), frameMs);
            if (!read) {
                return std::unexpected(read.error());
            }
            if (!*read) {
                break;
            }
            held = std::move(frame);
            haveFrame = true;
            if (frameMs + std::max(1.0, m_reader->frameDurationMs) > timeMs) {
                break;
            }
            if (m_lastRequestedMs >= 0.0 && frameMs >= timeMs + 2000.0) {
                break;
            }
        }
        if (!haveFrame) {
            if (m_hasCache) {
                return m_cache;
            }
            return std::unexpected("cannot decode video preview frame");
        }
        m_lastRequestedMs = timeMs;
        auto converted =
            makePreviewYuv(held.get(), frameMs, m_reader->rotation,
                           m_reader->colorSpace, m_reader->fullRange);
        if (!converted) {
            return std::unexpected(converted.error());
        }
        m_cache = std::move(*converted);
        m_hasCache = true;
        return m_cache;
    }

    std::expected<VideoPreviewFrame, std::string>
    frameAt(double timeMs) override
    {
        auto yuv = yuvAt(timeMs);
        if (!yuv) {
            return std::unexpected(yuv.error());
        }
        return makePreviewRgba(*yuv, m_maxWidth, m_maxHeight);
    }

    void setOutputSize(int width, int height) override
    {
        setMaxSize(width, height);
    }

    void setMaxSize(int width, int height)
    {
        if (width <= 0) {
            width = 1280;
        }
        if (height <= 0) {
            height = 1280;
        }
        m_maxWidth = width;
        m_maxHeight = height;
    }

private:
    std::unique_ptr<VideoReader> m_reader;
    int m_maxWidth = 1280;
    int m_maxHeight = 1280;
    bool m_hasCache = false;
    double m_lastRequestedMs = -1.0;
    VideoPreviewFrame m_cache;
};

std::expected<AudioPcm, std::string> extractAudioStream(AVFormatContext *format,
                                                        int streamIndex,
                                                        int sampleRate,
                                                        int channels)
{
    if (sampleRate <= 0 || channels <= 0) {
        return std::unexpected("invalid audio extraction format");
    }
    AVStream *stream = format->streams[streamIndex];
    const AVCodec *codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (!codec) {
        return std::unexpected("audio decoder is not available");
    }
    CodecPtr decoder(avcodec_alloc_context3(codec));
    if (!decoder ||
        avcodec_parameters_to_context(decoder.get(), stream->codecpar) < 0 ||
        avcodec_open2(decoder.get(), codec, nullptr) < 0)
    {
        return std::unexpected("cannot open audio decoder");
    }
    decoder->pkt_timebase = stream->time_base;

    PacketPtr packet(av_packet_alloc());
    FramePtr frame(av_frame_alloc());
    if (!packet || !frame) {
        return std::unexpected("cannot allocate audio decode buffers");
    }
    SwrPtr swr;
    AudioPcm result;
    result.sampleRate = sampleRate;
    result.channels = channels;
    auto append = [&](AVFrame *input) -> std::expected<void, std::string> {
        if (!swr) {
            AVChannelLayout inputLayout{};
            if (input->ch_layout.nb_channels > 0) {
                av_channel_layout_copy(&inputLayout, &input->ch_layout);
            }
            else {
                av_channel_layout_default(&inputLayout, 1);
            }
            AVChannelLayout outputLayout{};
            av_channel_layout_default(&outputLayout, channels);
            SwrContext *raw = nullptr;
            const int status = swr_alloc_set_opts2(
                &raw, &outputLayout, AV_SAMPLE_FMT_S16, sampleRate,
                &inputLayout, static_cast<AVSampleFormat>(input->format),
                input->sample_rate, 0, nullptr);
            av_channel_layout_uninit(&inputLayout);
            av_channel_layout_uninit(&outputLayout);
            if (status < 0 || !raw || swr_init(raw) < 0) {
                if (raw) {
                    swr_free(&raw);
                }
                return std::unexpected("cannot initialize audio resampler");
            }
            swr.reset(raw);
        }
        const int outSamples = static_cast<int>(av_rescale_rnd(
            swr_get_delay(swr.get(), input->sample_rate) + input->nb_samples,
            sampleRate, input->sample_rate, AV_ROUND_UP));
        if (outSamples <= 0) {
            return {};
        }
        const std::size_t oldSize = result.samples.size();
        result.samples.resize(oldSize +
                              static_cast<std::size_t>(outSamples) * channels);
        std::uint8_t *planes[1] = {
            reinterpret_cast<std::uint8_t *>(result.samples.data() + oldSize)};
        const int converted =
            swr_convert(swr.get(), planes, outSamples,
                        const_cast<const std::uint8_t **>(input->extended_data),
                        input->nb_samples);
        if (converted < 0) {
            return std::unexpected("cannot resample audio");
        }
        result.samples.resize(oldSize +
                              static_cast<std::size_t>(converted) * channels);
        return {};
    };
    auto drain = [&]() -> std::expected<void, std::string> {
        while (true) {
            const int status =
                avcodec_receive_frame(decoder.get(), frame.get());
            if (status == AVERROR(EAGAIN) || status == AVERROR_EOF) {
                return {};
            }
            if (status < 0) {
                return std::unexpected("cannot decode audio frame: " +
                                       avError(status));
            }
            auto appended = append(frame.get());
            av_frame_unref(frame.get());
            if (!appended) {
                return appended;
            }
        }
    };
    while (true) {
        const int read = av_read_frame(format, packet.get());
        if (read == AVERROR_EOF) {
            break;
        }
        if (read < 0) {
            return std::unexpected("cannot read audio packet: " +
                                   avError(read));
        }
        if (packet->stream_index != streamIndex) {
            av_packet_unref(packet.get());
            continue;
        }
        const int sent = avcodec_send_packet(decoder.get(), packet.get());
        av_packet_unref(packet.get());
        if (sent < 0 && sent != AVERROR(EAGAIN)) {
            return std::unexpected("cannot send audio packet: " +
                                   avError(sent));
        }
        auto drained = drain();
        if (!drained) {
            return std::unexpected(drained.error());
        }
    }
    avcodec_send_packet(decoder.get(), nullptr);
    auto drained = drain();
    if (!drained) {
        return std::unexpected(drained.error());
    }
    if (result.samples.empty()) {
        return std::unexpected("recording has no audio track");
    }
    return result;
}

class FfmpegVideoEditor final : public VideoEditor
{
public:
    std::expected<VideoInfo, std::string>
    probe(const std::filesystem::path &input) override
    {
        auto formatResult = openFileInput(input);
        if (!formatResult) {
            return std::unexpected(formatResult.error());
        }
        AVFormatContext *format = formatResult->get();
        const int videoIndex =
            av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (videoIndex < 0) {
            return std::unexpected("video stream not found");
        }
        AVStream *video = format->streams[videoIndex];
        VideoInfo info;
        info.width = video->codecpar->width;
        info.height = video->codecpar->height;
        AVRational rate = video->avg_frame_rate;
        if (rate.num <= 0 || rate.den <= 0) {
            rate = video->r_frame_rate;
        }
        info.fps = rate.num > 0 && rate.den > 0
                       ? static_cast<double>(rate.num) / rate.den
                       : 25.0;
        if (info.fps <= 0.0) {
            info.fps = 25.0;
        }
        if (format->duration != AV_NOPTS_VALUE && format->duration > 0) {
            info.durationMs = static_cast<double>(format->duration) / 1000.0;
        }
        else if (video->duration != AV_NOPTS_VALUE && video->duration > 0) {
            info.durationMs = static_cast<double>(av_rescale_q(
                video->duration, video->time_base, AVRational{1, 1000}));
        }
        const int audioIndex =
            av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
        info.hasAudio = audioIndex >= 0;
        info.videoBitRate = video->codecpar->bit_rate;
        if (info.videoBitRate <= 0 && format->bit_rate > 0) {
            std::int64_t audioRate = 0;
            if (audioIndex >= 0 && format->streams[audioIndex]) {
                audioRate = format->streams[audioIndex]->codecpar->bit_rate;
            }
            if (audioRate <= 0 && info.hasAudio) {
                audioRate = 128000;
            }
            info.videoBitRate =
                std::max<std::int64_t>(50000, format->bit_rate - audioRate);
        }
        if (info.videoBitRate <= 0 && info.durationMs > 0.0) {
            std::error_code sizeError;
            auto fileSize = std::filesystem::file_size(input, sizeError);
            if (!sizeError && fileSize > 0) {
                const double totalRate = static_cast<double>(fileSize) * 8.0 *
                                         1000.0 / info.durationMs;
                const double audioRate = info.hasAudio ? 128000.0 : 0.0;
                info.videoBitRate = static_cast<std::int64_t>(
                    std::max(50000.0, totalRate - audioRate));
            }
        }
        if (info.width <= 16 || info.height <= 16) {
            return std::unexpected("invalid video size");
        }
        return info;
    }

    std::expected<VideoFrame, std::string>
    frameAt(const std::filesystem::path &input, double timeMs) override
    {
        auto created = createVideoPreview(input, 0, 0);
        if (!created) {
            return std::unexpected(created.error());
        }
        auto previewFrame = (*created)->frameAt(timeMs);
        if (!previewFrame) {
            return std::unexpected(previewFrame.error());
        }
        VideoFrame result;
        result.timestampMs = previewFrame->timestampMs;
        result.image.width = previewFrame->rgbaWidth;
        result.image.height = previewFrame->rgbaHeight;
        result.image.stride = previewFrame->rgbaWidth * 4;
        result.image.pixels = std::move(previewFrame->rgba);
        return result;
    }

    std::expected<AudioPcm, std::string>
    extractAudio(const std::filesystem::path &input, int sampleRate,
                 int channels) override
    {
        auto formatResult = openFileInput(input);
        if (!formatResult) {
            return std::unexpected(formatResult.error());
        }
        const int audioIndex = av_find_best_stream(
            formatResult->get(), AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
        if (audioIndex < 0) {
            return std::unexpected("recording has no audio track");
        }
        return extractAudioStream(formatResult->get(), audioIndex, sampleRate,
                                  channels);
    }

    std::expected<void, std::string>
    exportTrimmed(const std::filesystem::path &input,
                  const std::filesystem::path &output,
                  const VideoEditOptions &options) override;
};

struct OutputStreamState
{
    AVFormatContext *format = nullptr;
    AVStream *videoStream = nullptr;
    AVStream *audioStream = nullptr;
    CodecPtr videoEncoder;
    CodecPtr audioEncoder;
    FramePtr videoFrame;
    FramePtr audioFrame;
    SwsPtr videoSws;
    std::vector<AVPacket *> packets;
    int outWidth = 0;
    int outHeight = 0;
    int fpsInt = 25;
    int frameIndex = 0;
    int audioFrameSize = 1024;
    std::int64_t audioPts = 0;
    std::vector<float> pendingAudio;

    ~OutputStreamState()
    {
        for (AVPacket *packet : packets) {
            av_packet_free(&packet);
        }
        if (format) {
            avformat_free_context(format);
        }
    }
};

bool drainEncoder(AVCodecContext *encoder, AVStream *stream,
                  std::vector<AVPacket *> &packets, std::string &error)
{
    AVPacket *packet = av_packet_alloc();
    if (!packet) {
        error = "cannot allocate output packet";
        return false;
    }
    while (true) {
        const int status = avcodec_receive_packet(encoder, packet);
        if (status == AVERROR(EAGAIN) || status == AVERROR_EOF) {
            av_packet_free(&packet);
            return true;
        }
        if (status < 0) {
            error = "cannot encode output packet: " + avError(status);
            av_packet_free(&packet);
            return false;
        }
        packet->stream_index = stream->index;
        av_packet_rescale_ts(packet, encoder->time_base, stream->time_base);
        packets.push_back(packet);
        packet = av_packet_alloc();
        if (!packet) {
            error = "cannot allocate output packet";
            return false;
        }
    }
}

std::expected<void, std::string>
openEncoders(OutputStreamState &state, const VideoInfo &info,
             const std::filesystem::path &output, bool withAudio,
             VideoExportQuality quality)
{
    const AVCodec *videoCodec = avcodec_find_encoder_by_name("libx264");
    if (!videoCodec) {
        videoCodec = avcodec_find_encoder(AV_CODEC_ID_H264);
    }
    if (!videoCodec) {
        return std::unexpected("H.264 encoder is not available");
    }
    AVCodecContext *video = avcodec_alloc_context3(videoCodec);
    if (!video) {
        return std::unexpected("cannot allocate video encoder");
    }
    state.videoEncoder.reset(video);
    const bool rotated = false;
    (void)rotated;
    state.fpsInt = std::max(
        1, static_cast<int>(std::lround(std::clamp(info.fps, 1.0, 60.0))));
    video->width = state.outWidth;
    video->height = state.outHeight;
    video->pix_fmt = AV_PIX_FMT_YUV420P;
    video->time_base = AVRational{1, state.fpsInt};
    video->framerate = AVRational{state.fpsInt, 1};
    video->max_b_frames = 0;
    video->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    // Never spend more bits than the imported video: presets are fractions of
    // the source video bitrate, with High capped at 100% of the source.
    double qualityFactor = 0.8;
    const char *preset = "fast";
    int audioBitRate = 96000;
    int gopSeconds = 2;
    if (quality == VideoExportQuality::Compact) {
        qualityFactor = 0.5;
        preset = "fast";
        audioBitRate = 64000;
        gopSeconds = 5;
    }
    else if (quality == VideoExportQuality::High) {
        qualityFactor = 1.0;
        preset = "medium";
        audioBitRate = 128000;
        gopSeconds = 2;
    }
    std::int64_t sourceVideoBitRate = info.videoBitRate;
    if (sourceVideoBitRate <= 0) {
        sourceVideoBitRate = static_cast<std::int64_t>(state.outWidth) *
                             static_cast<std::int64_t>(state.outHeight) *
                             static_cast<std::int64_t>(state.fpsInt) / 30;
    }
    const std::int64_t targetBitRate = std::clamp<std::int64_t>(
        static_cast<std::int64_t>(static_cast<double>(sourceVideoBitRate) *
                                  qualityFactor),
        50000, 50000000);
    video->bit_rate = targetBitRate;
    video->rc_max_rate = targetBitRate;
    video->rc_buffer_size = static_cast<int>(
        std::min<std::int64_t>(targetBitRate * 2, 2000000000LL));
    video->gop_size = state.fpsInt * gopSeconds;
    av_opt_set(video->priv_data, "preset", preset, 0);
    if (avcodec_open2(video, videoCodec, nullptr) < 0) {
        return std::unexpected("cannot open video encoder");
    }

    AVCodecContext *audio = nullptr;
    if (withAudio) {
        const AVCodec *audioCodec = avcodec_find_encoder_by_name("aac");
        if (!audioCodec) {
            audioCodec = avcodec_find_encoder(AV_CODEC_ID_AAC);
        }
        if (!audioCodec) {
            return std::unexpected("AAC encoder is not available");
        }
        audio = avcodec_alloc_context3(audioCodec);
        if (!audio) {
            return std::unexpected("cannot allocate audio encoder");
        }
        state.audioEncoder.reset(audio);
        audio->sample_rate = 48000;
        audio->bit_rate = audioBitRate;
        av_channel_layout_default(&audio->ch_layout, 2);
        audio->sample_fmt =
            audioCodec->sample_fmts &&
                    audioCodec->sample_fmts[0] != AV_SAMPLE_FMT_NONE
                ? audioCodec->sample_fmts[0]
                : AV_SAMPLE_FMT_FLTP;
        audio->time_base = AVRational{1, 48000};
        audio->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        if (avcodec_open2(audio, audioCodec, nullptr) < 0) {
            return std::unexpected("cannot open audio encoder");
        }
        state.audioFrameSize = audio->frame_size > 0 ? audio->frame_size : 1024;
    }

    const std::string name = pathUtf8(output);
    if (avformat_alloc_output_context2(&state.format, nullptr, "mp4",
                                       name.c_str()) < 0 ||
        !state.format)
    {
        return std::unexpected("cannot create output MP4 file");
    }
    state.format->interrupt_callback.callback = nullptr;
    state.videoStream = avformat_new_stream(state.format, nullptr);
    if (!state.videoStream) {
        return std::unexpected("cannot create output video stream");
    }
    state.videoStream->time_base = video->time_base;
    if (avcodec_parameters_from_context(state.videoStream->codecpar, video) < 0)
    {
        return std::unexpected("cannot configure output video stream");
    }
    if (withAudio) {
        state.audioStream = avformat_new_stream(state.format, nullptr);
        if (!state.audioStream) {
            return std::unexpected("cannot create output audio stream");
        }
        state.audioStream->time_base = state.audioEncoder->time_base;
        if (avcodec_parameters_from_context(state.audioStream->codecpar,
                                            state.audioEncoder.get()) < 0)
        {
            return std::unexpected("cannot configure output audio stream");
        }
    }
    if (avio_open(&state.format->pb, name.c_str(), AVIO_FLAG_WRITE) < 0 ||
        !state.format->pb)
    {
        return std::unexpected("cannot open output MP4 file for writing");
    }
    if (avformat_write_header(state.format, nullptr) < 0) {
        avio_closep(&state.format->pb);
        return std::unexpected("cannot start writing edited MP4");
    }

    state.videoFrame.reset(av_frame_alloc());
    if (!state.videoFrame) {
        return std::unexpected("cannot allocate video encoder frame");
    }
    state.videoFrame->format = video->pix_fmt;
    state.videoFrame->width = state.outWidth;
    state.videoFrame->height = state.outHeight;
    if (av_frame_get_buffer(state.videoFrame.get(), 32) < 0) {
        return std::unexpected("cannot allocate video encoder frame buffer");
    }
    state.videoSws.reset(
        sws_getContext(state.outWidth, state.outHeight, AV_PIX_FMT_RGBA,
                       state.outWidth, state.outHeight, AV_PIX_FMT_YUV420P,
                       SWS_BILINEAR, nullptr, nullptr, nullptr));
    if (!state.videoSws) {
        return std::unexpected("cannot create export color converter");
    }
    if (withAudio) {
        state.audioFrame.reset(av_frame_alloc());
        if (!state.audioFrame) {
            return std::unexpected("cannot allocate audio encoder frame");
        }
        state.audioFrame->format = state.audioEncoder->sample_fmt;
        state.audioFrame->sample_rate = 48000;
        av_channel_layout_copy(&state.audioFrame->ch_layout,
                               &state.audioEncoder->ch_layout);
        state.audioFrame->nb_samples = state.audioFrameSize;
        if (av_frame_get_buffer(state.audioFrame.get(), 0) < 0) {
            return std::unexpected(
                "cannot allocate audio encoder frame buffer");
        }
    }
    return {};
}

bool sendVideoRgba(OutputStreamState &state, const std::uint8_t *rgba,
                   std::string &error)
{
    AVFrame *frame = state.videoFrame.get();
    if (av_frame_make_writable(frame) < 0) {
        error = "cannot prepare video encoder frame";
        return false;
    }
    const std::uint8_t *source[4] = {rgba, nullptr, nullptr, nullptr};
    const int sourceLinesizes[4] = {state.outWidth * 4, 0, 0, 0};
    if (sws_scale(state.videoSws.get(), source, sourceLinesizes, 0,
                  state.outHeight, frame->data, frame->linesize) <= 0)
    {
        error = "cannot convert video frame for encoding";
        return false;
    }
    frame->pts = state.frameIndex++;
    const int sent = avcodec_send_frame(state.videoEncoder.get(), frame);
    if (sent < 0) {
        error = "cannot encode output video frame: " + avError(sent);
        return false;
    }
    return drainEncoder(state.videoEncoder.get(), state.videoStream,
                        state.packets, error);
}

bool flushAudioChunk(OutputStreamState &state, const float *samples, int frames,
                     std::string &error)
{
    AVFrame *frame = state.audioFrame.get();
    if (av_frame_make_writable(frame) < 0) {
        error = "cannot prepare audio encoder frame";
        return false;
    }
    const int channels = state.audioEncoder->ch_layout.nb_channels;
    if (state.audioEncoder->sample_fmt == AV_SAMPLE_FMT_FLTP) {
        for (int c = 0; c < channels; ++c) {
            auto *plane = reinterpret_cast<float *>(frame->extended_data[c]);
            for (int i = 0; i < frames; ++i) {
                plane[i] = samples[static_cast<std::size_t>(i) * channels + c];
            }
        }
    }
    else if (state.audioEncoder->sample_fmt == AV_SAMPLE_FMT_S16P) {
        for (int c = 0; c < channels; ++c) {
            auto *plane =
                reinterpret_cast<std::int16_t *>(frame->extended_data[c]);
            for (int i = 0; i < frames; ++i) {
                plane[i] = static_cast<std::int16_t>(
                    std::clamp(
                        samples[static_cast<std::size_t>(i) * channels + c],
                        -1.0f, 1.0f) *
                    32767.0f);
            }
        }
    }
    frame->nb_samples = frames;
    frame->pts = state.audioPts;
    state.audioPts += frames;
    const int sent = avcodec_send_frame(state.audioEncoder.get(), frame);
    if (sent < 0) {
        error = "cannot encode output audio frame: " + avError(sent);
        return false;
    }
    return drainEncoder(state.audioEncoder.get(), state.audioStream,
                        state.packets, error);
}

bool feedAudio(OutputStreamState &state, const float *samples, int frames,
               bool flush, std::string &error)
{
    if (frames > 0 && samples) {
        state.pendingAudio.insert(state.pendingAudio.end(), samples,
                                  samples +
                                      static_cast<std::size_t>(frames) * 2);
    }
    const std::size_t frameSize =
        static_cast<std::size_t>(state.audioFrameSize);
    while (state.pendingAudio.size() >= frameSize * 2) {
        const float *chunk = state.pendingAudio.data();
        if (!flushAudioChunk(state, chunk, state.audioFrameSize, error)) {
            return false;
        }
        state.pendingAudio.erase(
            state.pendingAudio.begin(),
            state.pendingAudio.begin() +
                static_cast<std::ptrdiff_t>(frameSize * 2));
    }
    if (flush && !state.pendingAudio.empty()) {
        const int remaining = static_cast<int>(state.pendingAudio.size() / 2);
        state.pendingAudio.resize(frameSize * 2, 0.0f);
        if (!flushAudioChunk(state, state.pendingAudio.data(),
                             state.audioFrameSize, error))
        {
            return false;
        }
        state.pendingAudio.clear();
        (void)remaining;
    }
    return true;
}

std::string activeSubtitle(const VideoEditOptions &options, double originalMs)
{
    if (!options.burnSubtitles) {
        return {};
    }
    for (const auto &cue : options.subtitles) {
        if (originalMs >= cue.startMs && originalMs <= cue.endMs &&
            !cue.text.empty())
        {
            return cue.text;
        }
    }
    return {};
}

std::expected<void, std::string>
FfmpegVideoEditor::exportTrimmed(const std::filesystem::path &input,
                                 const std::filesystem::path &output,
                                 const VideoEditOptions &options)
{
    auto infoResult = probe(input);
    if (!infoResult) {
        return std::unexpected(infoResult.error());
    }
    const VideoInfo info = *infoResult;
    std::vector<VideoSegment> segments;
    if (!options.segments.empty()) {
        for (auto segment : options.segments) {
            if (segment.deleted) {
                continue;
            }
            segment.startMs = std::clamp(segment.startMs, 0.0, info.durationMs);
            segment.endMs = std::clamp(segment.endMs, 0.0, info.durationMs);
            if (segment.endMs - segment.startMs >= 10.0) {
                segments.push_back(segment);
            }
        }
        std::sort(segments.begin(), segments.end(),
                  [](const VideoSegment &a, const VideoSegment &b) {
                      return a.startMs < b.startMs;
                  });
    }
    else {
        const double trimStart =
            std::clamp(options.trimStartMs, 0.0, info.durationMs);
        const double trimEnd =
            options.trimEndMs > trimStart
                ? std::min(options.trimEndMs, info.durationMs)
                : info.durationMs;
        if (trimEnd - trimStart >= 10.0) {
            segments.push_back(VideoSegment{trimStart, trimEnd});
        }
    }
    double totalRange = 0.0;
    for (const auto &segment : segments) {
        totalRange += segment.endMs - segment.startMs;
    }
    if (totalRange < 50.0) {
        return std::unexpected("trim range is too small");
    }
    std::error_code ec;
    const auto parent = output.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            return std::unexpected("cannot create output directory");
        }
    }

    auto videoReaderResult = openVideoReader(input, true);
    if (!videoReaderResult) {
        return std::unexpected(videoReaderResult.error());
    }
    auto videoReader = std::move(*videoReaderResult);
    AVStream *inputVideoStream =
        videoReader->format->streams[videoReader->streamIndex];

    auto inputFormatResult = openFileInput(input);
    if (!inputFormatResult) {
        return std::unexpected(inputFormatResult.error());
    }
    AVFormatContext *audioFormat = inputFormatResult->get();
    const int audioIndex = av_find_best_stream(audioFormat, AVMEDIA_TYPE_AUDIO,
                                               -1, -1, nullptr, 0);
    const bool withAudio = info.hasAudio && audioIndex >= 0;

    const bool swap =
        videoReader->rotation == 90 || videoReader->rotation == 270;
    const int outWidth = swap ? info.height : info.width;
    const int outHeight = swap ? info.width : info.height;
    OutputStreamState state;
    state.outWidth = outWidth;
    state.outHeight = outHeight;
    auto encoders =
        openEncoders(state, info, output, withAudio, options.quality);
    if (!encoders) {
        if (state.format && state.format->pb) {
            avio_closep(&state.format->pb);
        }
        std::filesystem::remove(output, ec);
        return std::unexpected(encoders.error());
    }

    auto fail = [&](std::string message) -> std::expected<void, std::string> {
        if (state.format && state.format->pb) {
            avio_closep(&state.format->pb);
        }
        state.format->pb = nullptr;
        std::filesystem::remove(output, ec);
        return std::unexpected(std::move(message));
    };

    std::string error;
    double lastProgress = -1.0;
    double outputBaseMs = 0.0;
    for (const auto &segment : segments) {
        if (error.size()) {
            break;
        }
        auto seek = videoReader->seek(segment.startMs);
        if (!seek) {
            error = seek.error();
            break;
        }
        FramePtr heldFrame;
        double frameMs = 0.0;
        while (true) {
            FramePtr frame(av_frame_alloc());
            if (!frame) {
                error = "cannot allocate video decode frame";
                break;
            }
            auto read = videoReader->readFrame(frame.get(), frameMs);
            if (!read) {
                error = read.error();
                break;
            }
            if (!*read) {
                break;
            }
            if (frameMs < segment.startMs - 0.5) {
                continue;
            }
            if (frameMs >= segment.endMs) {
                break;
            }
            heldFrame = std::move(frame);
            auto system = videoReader->toSystemFrame(heldFrame.get());
            if (!system) {
                error = system.error();
                break;
            }
            const int decodeW = (*system)->width;
            const int decodeH = (*system)->height;
            const auto yuv =
                makePreviewYuv(system->get(), frameMs, videoReader->rotation,
                               videoReader->colorSpace, videoReader->fullRange);
            if (!yuv) {
                error = yuv.error();
                break;
            }
            auto rgba = makePreviewRgba(*yuv, outWidth, outHeight);
            if (!rgba) {
                error = rgba.error();
                break;
            }
            (void)decodeW;
            (void)decodeH;
            const std::string subtitle = activeSubtitle(options, frameMs);
            if (!subtitle.empty()) {
                drawSubtitleOverlay(rgba->rgba.data(), rgba->rgbaWidth,
                                    rgba->rgbaHeight, subtitle);
            }
            if (!sendVideoRgba(state, rgba->rgba.data(), error)) {
                break;
            }
            const double progress = std::clamp(
                (outputBaseMs + (frameMs - segment.startMs)) / totalRange, 0.0,
                1.0);
            if (options.onProgress && progress != lastProgress) {
                lastProgress = progress;
                options.onProgress(progress);
            }
        }
        outputBaseMs += segment.endMs - segment.startMs;
    }
    if (error.empty() && state.frameIndex == 0) {
        error = "no video frames in selected range";
    }

    if (error.empty() && withAudio) {
        // Decode audio streaming per segment and feed the AAC encoder.
        for (const auto &segment : segments) {
            auto seek = [&]() -> bool {
                AVStream *stream = audioFormat->streams[audioIndex];
                const std::int64_t ts = av_rescale_q(
                    static_cast<std::int64_t>(segment.startMs * 1000.0),
                    AVRational{1, 1000000}, stream->time_base);
                return av_seek_frame(audioFormat, audioIndex, ts,
                                     AVSEEK_FLAG_BACKWARD) >= 0;
            };
            if (seek()) {
                AVStream *stream = audioFormat->streams[audioIndex];
                const AVCodec *codec =
                    avcodec_find_decoder(stream->codecpar->codec_id);
                CodecPtr decoder(avcodec_alloc_context3(codec));
                if (!decoder ||
                    avcodec_parameters_to_context(decoder.get(),
                                                  stream->codecpar) < 0 ||
                    avcodec_open2(decoder.get(), codec, nullptr) < 0)
                {
                    error = "cannot open audio decoder for export";
                    break;
                }
                decoder->pkt_timebase = stream->time_base;
                PacketPtr packet(av_packet_alloc());
                FramePtr frame(av_frame_alloc());
                SwrPtr swr;
                double fallbackFrameMs = segment.startMs;
                auto handleFrame = [&](AVFrame *input) -> bool {
                    if (!swr) {
                        AVChannelLayout inputLayout{};
                        if (input->ch_layout.nb_channels > 0) {
                            av_channel_layout_copy(&inputLayout,
                                                   &input->ch_layout);
                        }
                        else {
                            av_channel_layout_default(&inputLayout, 1);
                        }
                        AVChannelLayout outputLayout{};
                        av_channel_layout_default(&outputLayout, 2);
                        SwrContext *raw = nullptr;
                        const int status = swr_alloc_set_opts2(
                            &raw, &outputLayout, AV_SAMPLE_FMT_FLT, 48000,
                            &inputLayout,
                            static_cast<AVSampleFormat>(input->format),
                            input->sample_rate, 0, nullptr);
                        av_channel_layout_uninit(&inputLayout);
                        av_channel_layout_uninit(&outputLayout);
                        if (status < 0 || !raw || swr_init(raw) < 0) {
                            if (raw) {
                                swr_free(&raw);
                            }
                            error = "cannot initialize export audio resampler";
                            return false;
                        }
                        swr.reset(raw);
                    }
                    double frameStartMs = fallbackFrameMs;
                    const std::int64_t pts =
                        input->best_effort_timestamp != AV_NOPTS_VALUE
                            ? input->best_effort_timestamp
                            : input->pts;
                    if (pts != AV_NOPTS_VALUE) {
                        frameStartMs = static_cast<double>(pts) *
                                       av_q2d(stream->time_base) * 1000.0;
                    }
                    const double frameEndMs =
                        frameStartMs + static_cast<double>(input->nb_samples) *
                                           1000.0 /
                                           std::max(1, input->sample_rate);
                    fallbackFrameMs = frameEndMs;
                    if (frameEndMs <= segment.startMs ||
                        frameStartMs >= segment.endMs)
                    {
                        return true;
                    }
                    const std::int64_t maxOut = av_rescale_rnd(
                        swr_get_delay(swr.get(), input->sample_rate) +
                            input->nb_samples,
                        48000, input->sample_rate, AV_ROUND_UP);
                    if (maxOut <= 0) {
                        return true;
                    }
                    std::vector<float> converted(
                        static_cast<std::size_t>(maxOut) * 2);
                    std::uint8_t *planes[1] = {
                        reinterpret_cast<std::uint8_t *>(converted.data())};
                    const int got = swr_convert(
                        swr.get(), planes, static_cast<int>(maxOut),
                        const_cast<const std::uint8_t **>(input->extended_data),
                        input->nb_samples);
                    if (got < 0) {
                        error = "cannot resample export audio";
                        return false;
                    }
                    const double overlapStart =
                        std::max(frameStartMs, segment.startMs);
                    const double overlapEnd =
                        std::min(frameEndMs, segment.endMs);
                    if (overlapEnd <= overlapStart) {
                        return true;
                    }
                    int startSample = static_cast<int>(std::lround(
                        (overlapStart - frameStartMs) * 48000.0 / 1000.0));
                    int count = static_cast<int>(std::lround(
                        (overlapEnd - overlapStart) * 48000.0 / 1000.0));
                    startSample = std::clamp(startSample, 0, got);
                    count = std::clamp(count, 0, got - startSample);
                    if (count <= 0) {
                        return true;
                    }
                    return feedAudio(state,
                                     converted.data() +
                                         static_cast<std::size_t>(startSample) *
                                             2,
                                     count, false, error);
                };
                auto drainAudio = [&]() -> bool {
                    while (true) {
                        const int status =
                            avcodec_receive_frame(decoder.get(), frame.get());
                        if (status == AVERROR(EAGAIN) || status == AVERROR_EOF)
                        {
                            return true;
                        }
                        if (status < 0) {
                            error = "cannot decode export audio: " +
                                    avError(status);
                            return false;
                        }
                        const bool ok = handleFrame(frame.get());
                        av_frame_unref(frame.get());
                        if (!ok) {
                            return false;
                        }
                    }
                };
                bool done = false;
                while (!done && error.empty()) {
                    const int read = av_read_frame(audioFormat, packet.get());
                    if (read == AVERROR_EOF) {
                        break;
                    }
                    if (read < 0) {
                        error = "cannot read export audio packet";
                        break;
                    }
                    if (packet->stream_index != audioIndex) {
                        av_packet_unref(packet.get());
                        continue;
                    }
                    const int sent =
                        avcodec_send_packet(decoder.get(), packet.get());
                    av_packet_unref(packet.get());
                    if (sent < 0 && sent != AVERROR(EAGAIN)) {
                        error = "cannot send export audio packet";
                        break;
                    }
                    if (!drainAudio()) {
                        break;
                    }
                    if (fallbackFrameMs >= segment.endMs + 200.0) {
                        done = true;
                    }
                }
                if (error.empty()) {
                    avcodec_send_packet(decoder.get(), nullptr);
                    drainAudio();
                }
            }
            if (!error.empty()) {
                break;
            }
        }
        if (error.empty()) {
            feedAudio(state, nullptr, 0, true, error);
            if (error.empty()) {
                avcodec_send_frame(state.audioEncoder.get(), nullptr);
                drainEncoder(state.audioEncoder.get(), state.audioStream,
                             state.packets, error);
            }
        }
    }

    if (error.empty()) {
        avcodec_send_frame(state.videoEncoder.get(), nullptr);
        drainEncoder(state.videoEncoder.get(), state.videoStream, state.packets,
                     error);
    }
    if (!error.empty()) {
        return fail(std::move(error));
    }
    // Interleave packets by DTS before writing.
    std::sort(state.packets.begin(), state.packets.end(),
              [&](AVPacket *a, AVPacket *b) {
                  const AVStream *sa = state.format->streams[a->stream_index];
                  const AVStream *sb = state.format->streams[b->stream_index];
                  const double da = a->dts != AV_NOPTS_VALUE
                                        ? a->dts * av_q2d(sa->time_base)
                                        : 0.0;
                  const double db = b->dts != AV_NOPTS_VALUE
                                        ? b->dts * av_q2d(sb->time_base)
                                        : 0.0;
                  return da < db;
              });
    for (AVPacket *packet : state.packets) {
        av_packet_rescale_ts(
            packet, state.format->streams[packet->stream_index]->time_base,
            state.format->streams[packet->stream_index]->time_base);
        if (av_interleaved_write_frame(state.format, packet) < 0) {
            return fail("cannot write output packet");
        }
    }
    state.packets.clear();
    if (av_write_trailer(state.format) < 0) {
        return fail("cannot finalize edited MP4");
    }
    if (options.onProgress) {
        options.onProgress(1.0);
    }
    return {};
}
} // namespace

std::unique_ptr<VideoEditor> createVideoEditor()
{
    return std::make_unique<FfmpegVideoEditor>();
}

std::expected<std::unique_ptr<VideoPreview>, std::string>
createVideoPreview(const std::filesystem::path &input, int maxWidth,
                   int maxHeight)
{
    auto preview = std::make_unique<FfmpegVideoPreview>();
    preview->setMaxSize(maxWidth, maxHeight);
    if (auto initialized = preview->initialize(input); !initialized) {
        return std::unexpected(initialized.error());
    }
    return std::unique_ptr<VideoPreview>(std::move(preview));
}
} // namespace zenny::core
