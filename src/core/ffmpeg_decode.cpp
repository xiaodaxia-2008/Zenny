#include "ffmpeg_decode.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/mem.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>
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

int interruptCallback(void *opaque)
{
    auto *deadline =
        static_cast<std::chrono::steady_clock::time_point *>(opaque);
    if (!deadline) {
        return 0;
    }
    return std::chrono::steady_clock::now() >= *deadline ? 1 : 0;
}

struct MemoryInput
{
    const std::uint8_t *data = nullptr;
    std::size_t size = 0;
    std::size_t position = 0;
};

int memoryRead(void *opaque, std::uint8_t *buffer, int bufferSize)
{
    auto *input = static_cast<MemoryInput *>(opaque);
    if (!input || bufferSize <= 0) {
        return AVERROR(EINVAL);
    }
    if (input->position >= input->size) {
        return AVERROR_EOF;
    }
    const std::size_t count = std::min(input->size - input->position,
                                       static_cast<std::size_t>(bufferSize));
    std::memcpy(buffer, input->data + input->position, count);
    input->position += count;
    return static_cast<int>(count);
}

std::int64_t memorySeek(void *opaque, std::int64_t offset, int whence)
{
    auto *input = static_cast<MemoryInput *>(opaque);
    if (!input) {
        return AVERROR(EINVAL);
    }
    if (whence == AVSEEK_SIZE) {
        return static_cast<std::int64_t>(input->size);
    }
    if ((whence & AVSEEK_FORCE) != 0) {
        whence &= ~AVSEEK_FORCE;
    }
    std::int64_t target = 0;
    if (whence == SEEK_SET) {
        target = offset;
    }
    else if (whence == SEEK_CUR) {
        target = static_cast<std::int64_t>(input->position) + offset;
    }
    else if (whence == SEEK_END) {
        target = static_cast<std::int64_t>(input->size) + offset;
    }
    else {
        return AVERROR(EINVAL);
    }
    if (target < 0) {
        return AVERROR(EINVAL);
    }
    input->position =
        std::min<std::size_t>(static_cast<std::size_t>(target), input->size);
    return static_cast<std::int64_t>(input->position);
}

struct MemoryFormat
{
    std::unique_ptr<MemoryInput> input;
    AVFormatContext *format = nullptr;
    AVIOContext *io = nullptr;

    MemoryFormat() = default;
    MemoryFormat(const MemoryFormat &) = delete;
    MemoryFormat &operator=(const MemoryFormat &) = delete;

    MemoryFormat(MemoryFormat &&other) noexcept
        : input(std::move(other.input)), format(other.format), io(other.io)
    {
        other.format = nullptr;
        other.io = nullptr;
    }

    ~MemoryFormat()
    {
        if (format) {
            avformat_close_input(&format);
        }
        if (io) {
            av_freep(&io->buffer);
            avio_context_free(&io);
        }
    }
};

std::expected<MemoryFormat, std::string>
openMemoryFormat(std::span<const std::uint8_t> input,
                 std::chrono::milliseconds timeout,
                 std::chrono::steady_clock::time_point *deadlineOut)
{
    if (input.empty() || timeout.count() <= 0 || !deadlineOut) {
        return std::unexpected("audio input or timeout is invalid");
    }
    MemoryFormat result;
    result.input = std::make_unique<MemoryInput>();
    result.input->data = input.data();
    result.input->size = input.size();
    *deadlineOut = std::chrono::steady_clock::now() + timeout;

    auto *buffer = static_cast<std::uint8_t *>(av_malloc(32768));
    if (!buffer) {
        return std::unexpected("cannot allocate audio input buffer");
    }
    result.io = avio_alloc_context(buffer, 32768, 0, result.input.get(),
                                   &memoryRead, nullptr, &memorySeek);
    if (!result.io) {
        av_free(buffer);
        return std::unexpected("cannot allocate audio input context");
    }
    result.format = avformat_alloc_context();
    if (!result.format) {
        return std::unexpected("cannot allocate audio format context");
    }
    result.format->pb = result.io;
    result.format->flags |= AVFMT_FLAG_CUSTOM_IO;
    result.format->interrupt_callback.callback = &interruptCallback;
    result.format->interrupt_callback.opaque = deadlineOut;

    const int status =
        avformat_open_input(&result.format, nullptr, nullptr, nullptr);
    if (status < 0) {
        result.format = nullptr;
        return std::unexpected("cannot open audio input: " + avError(status));
    }
    if (avformat_find_stream_info(result.format, nullptr) < 0) {
        return std::unexpected("cannot read audio stream information");
    }
    return result;
}

struct Decoder
{
    AVCodecContext *context = nullptr;
    int streamIndex = -1;

    Decoder() = default;
    Decoder(const Decoder &) = delete;
    Decoder &operator=(const Decoder &) = delete;

    Decoder(Decoder &&other) noexcept
        : context(other.context), streamIndex(other.streamIndex)
    {
        other.context = nullptr;
    }

    ~Decoder()
    {
        if (context) {
            avcodec_free_context(&context);
        }
    }
};

std::expected<Decoder, std::string> openAudioDecoder(AVFormatContext *format,
                                                     int &streamIndex)
{
    streamIndex =
        av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (streamIndex < 0) {
        return std::unexpected("audio stream not found");
    }
    AVStream *stream = format->streams[streamIndex];
    const AVCodec *codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (!codec) {
        return std::unexpected("audio decoder is not available");
    }
    Decoder decoder;
    decoder.streamIndex = streamIndex;
    decoder.context = avcodec_alloc_context3(codec);
    if (!decoder.context) {
        return std::unexpected("cannot allocate audio decoder");
    }
    if (avcodec_parameters_to_context(decoder.context, stream->codecpar) < 0) {
        return std::unexpected("cannot configure audio decoder");
    }
    decoder.context->pkt_timebase = stream->time_base;
    if (avcodec_open2(decoder.context, codec, nullptr) < 0) {
        return std::unexpected("cannot open audio decoder");
    }
    return decoder;
}

struct SwrDeleter
{
    void operator()(SwrContext *value) const
    {
        swr_free(&value);
    }
};

std::expected<DecodedAudio, std::string>
decodeFromFormat(AVFormatContext *format, int requestedRate,
                 int requestedChannels,
                 std::chrono::steady_clock::time_point deadline)
{
    int streamIndex = -1;
    auto decoderResult = openAudioDecoder(format, streamIndex);
    if (!decoderResult) {
        return std::unexpected(decoderResult.error());
    }
    Decoder decoder = std::move(*decoderResult);

    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    if (!packet || !frame) {
        av_packet_free(&packet);
        av_frame_free(&frame);
        return std::unexpected("cannot allocate audio decode buffers");
    }

    struct Buffers
    {
        AVPacket *packet = nullptr;
        AVFrame *frame = nullptr;

        ~Buffers()
        {
            av_packet_free(&packet);
            av_frame_free(&frame);
        }
    } buffers{packet, frame};

    std::unique_ptr<SwrContext, SwrDeleter> swr;
    int targetRate = requestedRate;
    int targetChannels = requestedChannels;
    std::vector<std::int16_t> output;
    int outputRate = 0;
    int outputChannels = 0;

    auto appendFrame = [&](AVFrame *input) -> std::expected<void, std::string> {
        if (!swr) {
            if (targetRate <= 0) {
                targetRate = input->sample_rate;
            }
            if (targetChannels <= 0) {
                targetChannels = input->ch_layout.nb_channels;
            }
            if (targetRate <= 0 || targetChannels <= 0 ||
                input->sample_rate <= 0)
            {
                return std::unexpected("invalid decoded audio format");
            }
            AVChannelLayout inputLayout{};
            if (input->ch_layout.nb_channels > 0) {
                av_channel_layout_copy(&inputLayout, &input->ch_layout);
            }
            else {
                av_channel_layout_default(&inputLayout, 1);
            }
            AVChannelLayout outputLayout{};
            av_channel_layout_default(&outputLayout, targetChannels);
            SwrContext *raw = nullptr;
            const int status = swr_alloc_set_opts2(
                &raw, &outputLayout, AV_SAMPLE_FMT_S16, targetRate,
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
            outputRate = targetRate;
            outputChannels = targetChannels;
        }
        const int outSamples = static_cast<int>(av_rescale_rnd(
            swr_get_delay(swr.get(), input->sample_rate) + input->nb_samples,
            targetRate, input->sample_rate, AV_ROUND_UP));
        if (outSamples <= 0) {
            return {};
        }
        const std::size_t oldSize = output.size();
        output.resize(oldSize +
                      static_cast<std::size_t>(outSamples) * targetChannels);
        std::uint8_t *planes[1] = {
            reinterpret_cast<std::uint8_t *>(output.data() + oldSize)};
        const int converted =
            swr_convert(swr.get(), planes, outSamples,
                        const_cast<const std::uint8_t **>(input->extended_data),
                        input->nb_samples);
        if (converted < 0) {
            return std::unexpected("cannot resample audio");
        }
        output.resize(oldSize +
                      static_cast<std::size_t>(converted) * targetChannels);
        return {};
    };

    auto drain = [&]() -> std::expected<void, std::string> {
        while (true) {
            const int status = avcodec_receive_frame(decoder.context, frame);
            if (status == AVERROR(EAGAIN) || status == AVERROR_EOF) {
                return {};
            }
            if (status < 0) {
                return std::unexpected("cannot decode audio frame: " +
                                       avError(status));
            }
            auto appended = appendFrame(frame);
            av_frame_unref(frame);
            if (!appended) {
                return appended;
            }
        }
    };

    while (std::chrono::steady_clock::now() < deadline) {
        const int status = av_read_frame(format, packet);
        if (status == AVERROR_EOF) {
            break;
        }
        if (status < 0) {
            if (status == AVERROR_EXIT) {
                return std::unexpected("audio decoding timed out");
            }
            return std::unexpected("cannot read audio packet: " +
                                   avError(status));
        }
        if (packet->stream_index != streamIndex) {
            av_packet_unref(packet);
            continue;
        }
        const int sent = avcodec_send_packet(decoder.context, packet);
        av_packet_unref(packet);
        if (sent < 0 && sent != AVERROR(EAGAIN)) {
            return std::unexpected("cannot send audio packet: " +
                                   avError(sent));
        }
        auto drained = drain();
        if (!drained) {
            return std::unexpected(drained.error());
        }
    }
    if (std::chrono::steady_clock::now() >= deadline) {
        return std::unexpected("audio decoding timed out");
    }
    avcodec_send_packet(decoder.context, nullptr);
    auto drained = drain();
    if (!drained) {
        return std::unexpected(drained.error());
    }
    if (!swr) {
        return std::unexpected("audio stream contains no decodable frames");
    }
    DecodedAudio result;
    result.samples = std::move(output);
    result.sampleRate = outputRate;
    result.channels = outputChannels;
    return result;
}

struct WriteBuffer
{
    std::vector<std::uint8_t> bytes;
    std::size_t position = 0;
};

int writeBufferPacket(void *opaque, const std::uint8_t *buffer, int size)
{
    auto *output = static_cast<WriteBuffer *>(opaque);
    if (!output || size <= 0) {
        return 0;
    }
    if (output->bytes.size() <
        output->position + static_cast<std::size_t>(size))
    {
        output->bytes.resize(output->position + static_cast<std::size_t>(size));
    }
    std::memcpy(output->bytes.data() + output->position, buffer,
                static_cast<std::size_t>(size));
    output->position += static_cast<std::size_t>(size);
    return size;
}

std::int64_t seekBufferPacket(void *opaque, std::int64_t offset, int whence)
{
    auto *output = static_cast<WriteBuffer *>(opaque);
    if (!output) {
        return AVERROR(EINVAL);
    }
    if (whence == AVSEEK_SIZE) {
        return static_cast<std::int64_t>(output->bytes.size());
    }
    if ((whence & AVSEEK_FORCE) != 0) {
        whence &= ~AVSEEK_FORCE;
    }
    std::int64_t target = 0;
    if (whence == SEEK_SET) {
        target = offset;
    }
    else if (whence == SEEK_CUR) {
        target = static_cast<std::int64_t>(output->position) + offset;
    }
    else if (whence == SEEK_END) {
        target = static_cast<std::int64_t>(output->bytes.size()) + offset;
    }
    else {
        return AVERROR(EINVAL);
    }
    if (target < 0) {
        return AVERROR(EINVAL);
    }
    output->position = static_cast<std::size_t>(target);
    return target;
}

std::expected<std::vector<std::uint8_t>, std::string>
encodePcmToContainer(std::span<const std::uint8_t> pcm, int sampleRate,
                     int channels, const char *encoderName,
                     const char *muxerName, int bitRate,
                     std::chrono::milliseconds timeout)
{
    if (sampleRate <= 0 || channels <= 0 || pcm.empty() ||
        pcm.size() % (sizeof(std::int16_t) * channels) != 0)
    {
        return std::unexpected("invalid audio encoding input");
    }
    if (timeout.count() <= 0) {
        return std::unexpected("invalid audio encoding timeout");
    }
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    const AVCodec *encoder = avcodec_find_encoder_by_name(encoderName);
    if (!encoder) {
        return std::unexpected(std::string("audio encoder is not available: ") +
                               encoderName);
    }
    AVCodecContext *context = avcodec_alloc_context3(encoder);
    if (!context) {
        return std::unexpected("cannot allocate audio encoder");
    }

    struct ContextGuard
    {
        AVCodecContext **context = nullptr;

        ~ContextGuard()
        {
            if (context && *context) {
                avcodec_free_context(context);
            }
        }
    } contextGuard{&context};

    context->sample_rate = sampleRate;
    context->bit_rate = bitRate;
    av_channel_layout_default(&context->ch_layout, channels);
    context->sample_fmt =
        encoder->sample_fmts && encoder->sample_fmts[0] != AV_SAMPLE_FMT_NONE
            ? encoder->sample_fmts[0]
            : AV_SAMPLE_FMT_FLTP;
    context->time_base = AVRational{1, sampleRate};
    if (std::string_view(muxerName) == "mp4") {
        context->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }
    if (avcodec_open2(context, encoder, nullptr) < 0) {
        return std::unexpected("cannot open audio encoder");
    }

    AVChannelLayout inputLayout{};
    av_channel_layout_default(&inputLayout, channels);
    SwrContext *swrRaw = nullptr;
    if (swr_alloc_set_opts2(&swrRaw, &context->ch_layout, context->sample_fmt,
                            sampleRate, &inputLayout, AV_SAMPLE_FMT_S16,
                            sampleRate, 0, nullptr) < 0 ||
        !swrRaw || swr_init(swrRaw) < 0)
    {
        if (swrRaw) {
            swr_free(&swrRaw);
        }
        av_channel_layout_uninit(&inputLayout);
        return std::unexpected("cannot initialize audio encoder resampler");
    }
    std::unique_ptr<SwrContext, SwrDeleter> swr(swrRaw);
    av_channel_layout_uninit(&inputLayout);

    WriteBuffer output;
    constexpr int kIoBufferSize = 32768;
    auto *ioBuffer = static_cast<std::uint8_t *>(av_malloc(kIoBufferSize));
    if (!ioBuffer) {
        return std::unexpected("cannot allocate audio output buffer");
    }
    AVIOContext *io =
        avio_alloc_context(ioBuffer, kIoBufferSize, 1, &output, nullptr,
                           &writeBufferPacket, &seekBufferPacket);
    if (!io) {
        av_free(ioBuffer);
        return std::unexpected("cannot allocate audio output context");
    }
    AVFormatContext *format = nullptr;
    if (avformat_alloc_output_context2(&format, nullptr, muxerName, nullptr) <
            0 ||
        !format)
    {
        av_freep(&io->buffer);
        avio_context_free(&io);
        return std::unexpected("cannot create audio output container");
    }
    format->pb = io;
    format->flags |= AVFMT_FLAG_CUSTOM_IO;
    format->interrupt_callback.callback = &interruptCallback;
    format->interrupt_callback.opaque =
        const_cast<std::chrono::steady_clock::time_point *>(&deadline);
    AVStream *stream = avformat_new_stream(format, nullptr);
    if (!stream) {
        av_freep(&io->buffer);
        avio_context_free(&io);
        avformat_free_context(format);
        return std::unexpected("cannot create audio output stream");
    }
    stream->time_base = context->time_base;
    if (avcodec_parameters_from_context(stream->codecpar, context) < 0 ||
        avformat_write_header(format, nullptr) < 0)
    {
        av_freep(&io->buffer);
        avio_context_free(&io);
        avformat_free_context(format);
        return std::unexpected("cannot start audio output container");
    }

    AVFrame *frame = av_frame_alloc();
    AVPacket *packet = av_packet_alloc();
    if (!frame || !packet) {
        av_frame_free(&frame);
        av_packet_free(&packet);
        av_write_trailer(format);
        av_freep(&io->buffer);
        avio_context_free(&io);
        avformat_free_context(format);
        return std::unexpected("cannot allocate audio encoder buffers");
    }
    const int frameSize = context->frame_size > 0 ? context->frame_size : 1024;
    frame->format = context->sample_fmt;
    frame->sample_rate = sampleRate;
    av_channel_layout_copy(&frame->ch_layout, &context->ch_layout);
    frame->nb_samples = frameSize;
    if (av_frame_get_buffer(frame, 0) < 0) {
        av_frame_free(&frame);
        av_packet_free(&packet);
        av_write_trailer(format);
        av_freep(&io->buffer);
        avio_context_free(&io);
        avformat_free_context(format);
        return std::unexpected("cannot allocate audio encoder frame");
    }

    std::string error;
    auto writePackets = [&]() -> bool {
        while (true) {
            const int received = avcodec_receive_packet(context, packet);
            if (received == AVERROR(EAGAIN) || received == AVERROR_EOF) {
                return true;
            }
            if (received < 0) {
                error = "cannot encode audio: " + avError(received);
                return false;
            }
            packet->stream_index = stream->index;
            av_packet_rescale_ts(packet, context->time_base, stream->time_base);
            if (av_interleaved_write_frame(format, packet) < 0) {
                error = "cannot write audio packet";
                av_packet_unref(packet);
                return false;
            }
            av_packet_unref(packet);
        }
    };

    const std::size_t sampleCount =
        pcm.size() / (sizeof(std::int16_t) * channels);
    const std::size_t chunkSize = static_cast<std::size_t>(frameSize);
    std::size_t consumed = 0;
    std::int64_t nextPts = 0;
    while (consumed < sampleCount && error.empty() &&
           std::chrono::steady_clock::now() < deadline)
    {
        const int chunk =
            static_cast<int>(std::min(chunkSize, sampleCount - consumed));
        if (av_frame_make_writable(frame) < 0) {
            error = "cannot prepare audio encoder frame";
            break;
        }
        const std::uint8_t *inputPlane =
            pcm.data() + consumed * static_cast<std::size_t>(channels) *
                             sizeof(std::int16_t);
        const int converted = swr_convert(swr.get(), frame->extended_data,
                                          chunk, &inputPlane, chunk);
        if (converted < 0) {
            error = "cannot convert audio for encoder";
            break;
        }
        frame->nb_samples = converted;
        frame->pts = nextPts;
        nextPts += converted;
        consumed += static_cast<std::size_t>(chunk);
        const int sent = avcodec_send_frame(context, frame);
        if (sent < 0) {
            error = "cannot send audio frame to encoder: " + avError(sent);
            break;
        }
        if (!writePackets()) {
            break;
        }
    }
    if (error.empty() && std::chrono::steady_clock::now() >= deadline) {
        error = "audio encoding timed out";
    }
    if (error.empty()) {
        avcodec_send_frame(context, nullptr);
        writePackets();
    }
    if (error.empty() && av_write_trailer(format) < 0) {
        error = "cannot finalize audio container";
    }
    av_frame_free(&frame);
    av_packet_free(&packet);
    av_freep(&io->buffer);
    avio_context_free(&io);
    avformat_free_context(format);
    if (!error.empty()) {
        return std::unexpected(error);
    }
    return output.bytes;
}
} // namespace

std::expected<DecodedAudio, std::string>
decodeAudioFile(std::span<const std::uint8_t> input,
                std::chrono::milliseconds timeout)
{
    auto deadline = std::chrono::steady_clock::now() + timeout;
    auto formatResult = openMemoryFormat(input, timeout, &deadline);
    if (!formatResult) {
        return std::unexpected(formatResult.error());
    }
    return decodeFromFormat(formatResult->format, 0, 0, deadline);
}

std::expected<std::vector<std::uint8_t>, std::string>
encodeAudio(std::span<const std::uint8_t> pcm, int sampleRate, int channels,
            AudioExportFormat format, std::chrono::milliseconds timeout)
{
    if (format == AudioExportFormat::Mp3) {
        return encodePcmToContainer(pcm, sampleRate, channels, "libmp3lame",
                                    "mp3", 128000, timeout);
    }
    return encodePcmToContainer(pcm, sampleRate, channels, "aac", "mp4", 128000,
                                timeout);
}

std::expected<DecodedAudio, std::string>
decodeRecognitionAudio(std::span<const std::uint8_t> input, int sampleRate)
{
    if (sampleRate != 0 && sampleRate != 16000) {
        return std::unexpected("unsupported recognition sample rate");
    }
    const auto timeout = std::chrono::seconds(120);
    auto deadline = std::chrono::steady_clock::now() + timeout;
    auto formatResult = openMemoryFormat(input, timeout, &deadline);
    if (!formatResult) {
        return std::unexpected(formatResult.error());
    }
    auto decoded = decodeFromFormat(formatResult->format,
                                    sampleRate > 0 ? 16000 : 0, 1, deadline);
    if (!decoded) {
        return std::unexpected(decoded.error());
    }
    if (decoded->samples.size() > 16000ULL * 600 * decoded->channels) {
        return std::unexpected("decoded audio exceeds 10 minutes");
    }
    return decoded;
}
} // namespace zenny::core
