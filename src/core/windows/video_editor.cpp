#include "../video_editor.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <optional>
#include <propkey.h>
#include <propvarutil.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <windows.h>
#include <wrl/client.h>

namespace zenny::core
{
namespace
{
using Microsoft::WRL::ComPtr;

constexpr int kAudioRate = 48000;
constexpr int kAudioChannels = 2;

std::wstring utf8ToWide(std::string_view text)
{
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) {
        return {};
    }
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        result.data(), size);
    return result;
}

class MediaFoundationScope
{
public:
    MediaFoundationScope()
    {
        const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(comResult)) {
            comInitialized = true;
        }
        else if (comResult != RPC_E_CHANGED_MODE) {
            error = "cannot initialize COM for video processing";
            return;
        }
        if (FAILED(MFStartup(MF_VERSION))) {
            error = "cannot initialize Media Foundation";
            return;
        }
        mfStarted = true;
    }

    ~MediaFoundationScope()
    {
        if (mfStarted) {
            MFShutdown();
        }
        if (comInitialized) {
            CoUninitialize();
        }
    }

    std::string error;

    bool ok() const
    {
        return error.empty();
    }

private:
    bool comInitialized = false;
    bool mfStarted = false;
};

std::expected<ComPtr<IMFSourceReader>, std::string>
createVideoReader(const std::filesystem::path &input)
{
    ComPtr<IMFAttributes> attributes;
    if (SUCCEEDED(MFCreateAttributes(&attributes, 1)) && attributes) {
        attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }
    ComPtr<IMFSourceReader> reader;
    HRESULT hr = MFCreateSourceReaderFromURL(input.wstring().c_str(),
                                             attributes.Get(), &reader);
    if (FAILED(hr) || !reader) {
        return std::unexpected("cannot open video file");
    }
    hr = reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (SUCCEEDED(hr)) {
        hr = reader->SetStreamSelection(
            static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), TRUE);
    }
    if (FAILED(hr)) {
        return std::unexpected("cannot select video stream");
    }
    ComPtr<IMFMediaType> outputType;
    if (FAILED(MFCreateMediaType(&outputType)) || !outputType) {
        return std::unexpected("cannot create video output media type");
    }
    outputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    hr = reader->SetCurrentMediaType(
        static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr,
        outputType.Get());
    if (FAILED(hr)) {
        return std::unexpected("cannot configure video decoder output");
    }
    return reader;
}

struct VideoReaderState
{
    ComPtr<IMFSourceReader> reader;
    int width = 0;
    int height = 0;
    bool topDown = false;
    int absStride = 0;
};

std::expected<VideoReaderState, std::string>
openVideoState(const std::filesystem::path &input)
{
    auto reader = createVideoReader(input);
    if (!reader) {
        return std::unexpected(reader.error());
    }
    VideoReaderState state;
    state.reader = *reader;
    ComPtr<IMFMediaType> actual;
    HRESULT hr = state.reader->GetCurrentMediaType(
        static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), &actual);
    if (FAILED(hr) || !actual) {
        return std::unexpected("cannot read video decoder format");
    }
    UINT32 width = 0;
    UINT32 height = 0;
    if (FAILED(MFGetAttributeSize(actual.Get(), MF_MT_FRAME_SIZE, &width,
                                  &height)) ||
        width == 0 || height == 0)
    {
        return std::unexpected("invalid decoded video size");
    }
    state.width = static_cast<int>(width);
    state.height = static_cast<int>(height);
    UINT32 rawStride = 0;
    if (SUCCEEDED(actual->GetUINT32(MF_MT_DEFAULT_STRIDE, &rawStride))) {
        const auto stride = static_cast<INT32>(rawStride);
        state.absStride = static_cast<int>(std::abs(stride));
    }
    if (state.absStride < state.width * 4) {
        state.absStride = state.width * 4;
    }
    // SourceReader's video processor outputs top-down RGB32 frames.
    state.topDown = true;
    return state;
}

std::expected<ComPtr<IMFSourceReader>, std::string>
createAudioReader(const std::filesystem::path &input,
                  int sampleRate = kAudioRate, int channels = kAudioChannels)
{
    ComPtr<IMFSourceReader> reader;
    HRESULT hr =
        MFCreateSourceReaderFromURL(input.wstring().c_str(), nullptr, &reader);
    if (FAILED(hr) || !reader) {
        return std::unexpected("cannot open audio stream");
    }
    reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
    reader->SetStreamSelection(
        static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), TRUE);
    ComPtr<IMFMediaType> outputType;
    if (FAILED(MFCreateMediaType(&outputType)) || !outputType) {
        return std::unexpected("cannot create audio output media type");
    }
    outputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    outputType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    outputType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    outputType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,
                          static_cast<UINT32>(sampleRate));
    outputType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,
                          static_cast<UINT32>(channels));
    outputType->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT,
                          static_cast<UINT32>(channels * 2));
    outputType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,
                          static_cast<UINT32>(sampleRate * channels * 2));
    hr = reader->SetCurrentMediaType(
        static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), nullptr,
        outputType.Get());
    if (FAILED(hr)) {
        return std::unexpected("cannot configure audio decoder output");
    }
    return reader;
}

bool seekReader(IMFSourceReader *reader, double timeMs)
{
    if (!reader) {
        return false;
    }
    PROPVARIANT position;
    PropVariantInit(&position);
    position.vt = VT_I8;
    position.hVal.QuadPart =
        static_cast<LONGLONG>(std::max(0.0, timeMs) * 10000.0);
    const HRESULT hr = reader->SetCurrentPosition(GUID_NULL, position);
    PropVariantClear(&position);
    return SUCCEEDED(hr);
}

struct NextVideoFrame
{
    CapturedImage image;
    double originalMs = 0.0;
    double relativeMs = 0.0;
};

bool readNextVideoFrame(VideoReaderState &state, double trimStartMs,
                        double trimEndMs, NextVideoFrame &out, bool &eof)
{
    eof = false;
    while (true) {
        DWORD flags = 0;
        LONGLONG timestamp = 0;
        ComPtr<IMFSample> sample;
        const HRESULT hr = state.reader->ReadSample(
            static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, nullptr,
            &flags, &timestamp, &sample);
        if (FAILED(hr)) {
            eof = true;
            return false;
        }
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
            eof = true;
            return false;
        }
        if (!sample) {
            continue;
        }
        const double originalMs = static_cast<double>(timestamp) / 10000.0;
        if (originalMs >= trimEndMs) {
            eof = true;
            return false;
        }
        if (originalMs < trimStartMs - 1.0) {
            continue;
        }
        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(sample->ConvertToContiguousBuffer(&buffer)) || !buffer) {
            eof = true;
            return false;
        }
        BYTE *data = nullptr;
        DWORD maxLength = 0;
        DWORD currentLength = 0;
        if (FAILED(buffer->Lock(&data, &maxLength, &currentLength)) || !data) {
            eof = true;
            return false;
        }
        const int width = state.width;
        const int height = state.height;
        const int rowBytes = width * 4;
        const int stride = state.absStride;
        out.image = {};
        out.image.width = width;
        out.image.height = height;
        out.image.stride = rowBytes;
        out.image.pixels.resize(static_cast<std::size_t>(rowBytes) * height);
        if (state.topDown) {
            for (int y = 0; y < height; ++y) {
                std::memcpy(out.image.pixels.data() +
                                static_cast<std::size_t>(y) * rowBytes,
                            data + static_cast<std::size_t>(y) * stride,
                            rowBytes);
            }
        }
        else {
            for (int y = 0; y < height; ++y) {
                std::memcpy(out.image.pixels.data() +
                                static_cast<std::size_t>(y) * rowBytes,
                            data + static_cast<std::size_t>(height - 1 - y) *
                                       stride,
                            rowBytes);
            }
        }
        buffer->Unlock();
        out.originalMs = originalMs;
        out.relativeMs = std::max(0.0, originalMs - trimStartMs);
        return true;
    }
}

struct NextAudioChunk
{
    std::vector<std::int16_t> samples;
    int frames = 0;
    double relativeMs = 0.0;
};

bool readNextAudioChunk(IMFSourceReader *reader, double trimStartMs,
                        double trimEndMs, NextAudioChunk &out, bool &eof)
{
    eof = false;
    if (!reader) {
        eof = true;
        return false;
    }
    while (true) {
        DWORD flags = 0;
        LONGLONG timestamp = 0;
        ComPtr<IMFSample> sample;
        const HRESULT hr = reader->ReadSample(
            static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0, nullptr,
            &flags, &timestamp, &sample);
        if (FAILED(hr)) {
            eof = true;
            return false;
        }
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
            eof = true;
            return false;
        }
        if (!sample) {
            continue;
        }
        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(sample->ConvertToContiguousBuffer(&buffer)) || !buffer) {
            continue;
        }
        BYTE *data = nullptr;
        DWORD maxLength = 0;
        DWORD currentLength = 0;
        if (FAILED(buffer->Lock(&data, &maxLength, &currentLength)) || !data) {
            continue;
        }
        const int totalSamples = static_cast<int>(currentLength / 2);
        const int totalFrames = totalSamples / kAudioChannels;
        std::vector<std::int16_t> pcm(
            reinterpret_cast<const std::int16_t *>(data),
            reinterpret_cast<const std::int16_t *>(data) + totalSamples);
        buffer->Unlock();
        const double chunkStartMs = static_cast<double>(timestamp) / 10000.0;
        const double chunkEndMs =
            chunkStartMs +
            static_cast<double>(totalFrames) * 1000.0 / kAudioRate;
        if (chunkEndMs <= trimStartMs) {
            continue;
        }
        if (chunkStartMs >= trimEndMs) {
            eof = true;
            return false;
        }
        int skipFrames = 0;
        if (chunkStartMs < trimStartMs) {
            skipFrames = static_cast<int>(
                std::ceil((trimStartMs - chunkStartMs) * kAudioRate / 1000.0));
        }
        skipFrames = std::clamp(skipFrames, 0, totalFrames);
        int keepFrames = totalFrames - skipFrames;
        if (chunkStartMs +
                static_cast<double>(skipFrames) * 1000.0 / kAudioRate +
                static_cast<double>(keepFrames) * 1000.0 / kAudioRate >
            trimEndMs)
        {
            const double availableMs =
                trimEndMs - (chunkStartMs + static_cast<double>(skipFrames) *
                                                1000.0 / kAudioRate);
            keepFrames = std::clamp(
                static_cast<int>(std::floor(availableMs * kAudioRate / 1000.0)),
                0, keepFrames);
        }
        if (keepFrames <= 0) {
            continue;
        }
        out.samples.assign(
            pcm.begin() +
                static_cast<std::ptrdiff_t>(skipFrames * kAudioChannels),
            pcm.begin() + static_cast<std::ptrdiff_t>(
                              (skipFrames + keepFrames) * kAudioChannels));
        out.frames = keepFrames;
        out.relativeMs = std::max(0.0, chunkStartMs +
                                           static_cast<double>(skipFrames) *
                                               1000.0 / kAudioRate -
                                           trimStartMs);
        return true;
    }
}

class GdiSubtitleCanvas
{
public:
    GdiSubtitleCanvas(int width, int height) : m_width(width), m_height(height)
    {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        m_bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &m_bits,
                                    nullptr, 0);
        if (m_bitmap) {
            m_dc = CreateCompatibleDC(nullptr);
            if (m_dc) {
                m_oldBitmap = SelectObject(m_dc, m_bitmap);
            }
        }
    }

    ~GdiSubtitleCanvas()
    {
        if (m_dc) {
            if (m_oldBitmap) {
                SelectObject(m_dc, m_oldBitmap);
            }
            DeleteDC(m_dc);
        }
        if (m_bitmap) {
            DeleteObject(m_bitmap);
        }
    }

    bool valid() const
    {
        return m_dc && m_bits;
    }

    void drawSubtitle(const CapturedImage &frame, const std::string &text)
    {
        if (!valid() || text.empty() || frame.width != m_width ||
            frame.height != m_height)
        {
            return;
        }
        const int rowBytes = m_width * 4;
        for (int y = 0; y < m_height; ++y) {
            std::memcpy(static_cast<BYTE *>(m_bits) +
                            static_cast<std::size_t>(y) * rowBytes,
                        frame.pixels.data() +
                            static_cast<std::size_t>(y) * frame.stride,
                        rowBytes);
        }
        const std::wstring wide = utf8ToWide(text);
        const int fontHeight = std::clamp(m_height / 22, 18, 64);
        HFONT font =
            CreateFontW(-fontHeight, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                        CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                        DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
        HGDIOBJ oldFont = nullptr;
        if (font) {
            oldFont = SelectObject(m_dc, font);
        }
        SetBkMode(m_dc, TRANSPARENT);
        const RECT baseRect{m_width * 7 / 100, m_height * 76 / 100,
                            m_width * 93 / 100, m_height * 96 / 100};
        const int outline = std::max(1, fontHeight / 16);
        for (int dy = -outline; dy <= outline; ++dy) {
            for (int dx = -outline; dx <= outline; ++dx) {
                if (dx == 0 && dy == 0) {
                    continue;
                }
                RECT rect = baseRect;
                OffsetRect(&rect, dx, dy);
                SetTextColor(m_dc, RGB(0, 0, 0));
                DrawTextW(m_dc, wide.c_str(), -1, &rect,
                          DT_CENTER | DT_BOTTOM | DT_WORDBREAK | DT_NOPREFIX);
            }
        }
        RECT rect = baseRect;
        SetTextColor(m_dc, RGB(255, 255, 255));
        DrawTextW(m_dc, wide.c_str(), -1, &rect,
                  DT_CENTER | DT_BOTTOM | DT_WORDBREAK | DT_NOPREFIX);
        if (font) {
            SelectObject(m_dc, oldFont);
            DeleteObject(font);
        }
        GdiFlush();
        for (int y = 0; y < m_height; ++y) {
            std::memcpy(const_cast<std::uint8_t *>(frame.pixels.data()) +
                            static_cast<std::size_t>(y) * frame.stride,
                        static_cast<const BYTE *>(m_bits) +
                            static_cast<std::size_t>(y) * rowBytes,
                        rowBytes);
        }
    }

private:
    int m_width = 0;
    int m_height = 0;
    HBITMAP m_bitmap = nullptr;
    HDC m_dc = nullptr;
    HGDIOBJ m_oldBitmap = nullptr;
    void *m_bits = nullptr;
};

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

class WindowsVideoEditor final : public VideoEditor
{
public:
    std::expected<VideoInfo, std::string>
    probe(const std::filesystem::path &input) override
    {
        MediaFoundationScope scope;
        if (!scope.ok()) {
            return std::unexpected(scope.error);
        }
        ComPtr<IMFSourceReader> reader;
        HRESULT hr = MFCreateSourceReaderFromURL(input.wstring().c_str(),
                                                 nullptr, &reader);
        if (FAILED(hr) || !reader) {
            return std::unexpected("cannot open video file");
        }
        VideoInfo info;
        ComPtr<IMFMediaType> nativeVideo;
        if (SUCCEEDED(reader->GetNativeMediaType(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0,
                &nativeVideo)) &&
            nativeVideo)
        {
            UINT32 width = 0;
            UINT32 height = 0;
            if (SUCCEEDED(MFGetAttributeSize(
                    nativeVideo.Get(), MF_MT_FRAME_SIZE, &width, &height)))
            {
                info.width = static_cast<int>(width);
                info.height = static_cast<int>(height);
            }
            UINT32 fpsNumerator = 0;
            UINT32 fpsDenominator = 0;
            if (SUCCEEDED(MFGetAttributeRatio(nativeVideo.Get(),
                                              MF_MT_FRAME_RATE, &fpsNumerator,
                                              &fpsDenominator)) &&
                fpsDenominator != 0)
            {
                info.fps = static_cast<double>(fpsNumerator) /
                           static_cast<double>(fpsDenominator);
            }
        }
        PROPVARIANT durationVar;
        PropVariantInit(&durationVar);
        if (SUCCEEDED(reader->GetPresentationAttribute(
                static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE),
                MF_PD_DURATION, &durationVar)) &&
            durationVar.vt == VT_UI8)
        {
            info.durationMs =
                static_cast<double>(durationVar.uhVal.QuadPart) / 10000.0;
        }
        PropVariantClear(&durationVar);
        ComPtr<IMFMediaType> nativeAudio;
        info.hasAudio =
            SUCCEEDED(reader->GetNativeMediaType(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0,
                &nativeAudio)) &&
            nativeAudio;
        if (info.width <= 0 || info.height <= 0) {
            return std::unexpected("invalid video size");
        }
        if (info.fps <= 0.0) {
            info.fps = 25.0;
        }
        return info;
    }

    std::expected<AudioPcm, std::string>
    extractAudio(const std::filesystem::path &input, int sampleRate,
                 int channels) override
    {
        MediaFoundationScope scope;
        if (!scope.ok()) {
            return std::unexpected(scope.error);
        }
        if (sampleRate <= 0 || channels <= 0) {
            return std::unexpected("invalid audio extraction format");
        }
        auto readerResult = createAudioReader(input, sampleRate, channels);
        if (!readerResult) {
            return std::unexpected(readerResult.error());
        }
        IMFSourceReader *reader = readerResult->Get();
        AudioPcm result;
        result.sampleRate = sampleRate;
        result.channels = channels;
        while (true) {
            DWORD flags = 0;
            LONGLONG timestamp = 0;
            ComPtr<IMFSample> sample;
            const HRESULT hr = reader->ReadSample(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0,
                nullptr, &flags, &timestamp, &sample);
            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
                break;
            }
            if (!sample) {
                continue;
            }
            ComPtr<IMFMediaBuffer> buffer;
            if (FAILED(sample->ConvertToContiguousBuffer(&buffer)) || !buffer) {
                continue;
            }
            BYTE *data = nullptr;
            DWORD maxLength = 0;
            DWORD currentLength = 0;
            if (FAILED(buffer->Lock(&data, &maxLength, &currentLength)) ||
                !data)
            {
                continue;
            }
            const auto *pcm = reinterpret_cast<const std::int16_t *>(data);
            const std::size_t count = currentLength / sizeof(std::int16_t);
            result.samples.insert(result.samples.end(), pcm, pcm + count);
            buffer->Unlock();
        }
        if (result.samples.empty()) {
            return std::unexpected("recording has no audio track");
        }
        return result;
    }

    std::expected<VideoFrame, std::string>
    frameAt(const std::filesystem::path &input, double timeMs) override
    {
        MediaFoundationScope scope;
        if (!scope.ok()) {
            return std::unexpected(scope.error);
        }
        auto stateResult = openVideoState(input);
        if (!stateResult) {
            return std::unexpected(stateResult.error());
        }
        VideoReaderState state = std::move(*stateResult);
        seekReader(state.reader.Get(), std::max(0.0, timeMs));
        NextVideoFrame frame;
        bool eof = false;
        while (!eof) {
            if (readNextVideoFrame(state, 0.0, 1e12, frame, eof)) {
                // When seeking, return the first decoded frame at or after the
                // requested position; allow a small tolerance.
                if (frame.originalMs + 50.0 >= timeMs || eof) {
                    VideoFrame result;
                    result.image = std::move(frame.image);
                    result.timestampMs = frame.originalMs;
                    return result;
                }
            }
        }
        return std::unexpected("cannot decode video frame");
    }

    std::expected<void, std::string>
    exportTrimmed(const std::filesystem::path &input,
                  const std::filesystem::path &output,
                  const VideoEditOptions &options) override
    {
        MediaFoundationScope scope;
        if (!scope.ok()) {
            return std::unexpected(scope.error);
        }
        auto infoResult = probe(input);
        if (!infoResult) {
            return std::unexpected(infoResult.error());
        }
        const VideoInfo info = *infoResult;
        std::vector<VideoSegment> segments;
        if (!options.segments.empty()) {
            for (auto segment : options.segments) {
                segment.startMs =
                    std::clamp(segment.startMs, 0.0, info.durationMs);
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

        auto videoStateResult = openVideoState(input);
        if (!videoStateResult) {
            return std::unexpected(videoStateResult.error());
        }
        VideoReaderState videoState = std::move(*videoStateResult);

        ComPtr<IMFSourceReader> audioReader;
        if (info.hasAudio) {
            auto audioResult = createAudioReader(input);
            if (audioResult) {
                audioReader = *audioResult;
            }
        }

        ComPtr<IMFSinkWriter> writer;
        HRESULT hr = MFCreateSinkWriterFromURL(output.wstring().c_str(),
                                               nullptr, nullptr, &writer);
        if (FAILED(hr) || !writer) {
            return std::unexpected("cannot create output MP4 file");
        }
        const double fps =
            info.fps > 0.0 ? std::clamp(info.fps, 1.0, 60.0) : 25.0;
        const int outWidth = videoState.width;
        const int outHeight = videoState.height;
        const int fpsInt = std::max(1, static_cast<int>(std::lround(fps)));
        ComPtr<IMFMediaType> videoOut;
        MFCreateMediaType(&videoOut);
        videoOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        videoOut->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        MFSetAttributeSize(videoOut.Get(), MF_MT_FRAME_SIZE,
                           static_cast<UINT32>(outWidth),
                           static_cast<UINT32>(outHeight));
        MFSetAttributeRatio(videoOut.Get(), MF_MT_FRAME_RATE,
                            static_cast<UINT32>(fpsInt), 1);
        MFSetAttributeRatio(videoOut.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        videoOut->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        const std::uint64_t estimatedBitrate =
            static_cast<std::uint64_t>(outWidth) *
            static_cast<std::uint64_t>(outHeight) *
            static_cast<std::uint64_t>(fpsInt) / 12ULL;
        videoOut->SetUINT32(MF_MT_AVG_BITRATE,
                            static_cast<DWORD>(std::clamp<std::uint64_t>(
                                estimatedBitrate, 1000000ULL, 12000000ULL)));
        DWORD videoStream = 0;
        if (FAILED(writer->AddStream(videoOut.Get(), &videoStream))) {
            return std::unexpected("cannot add output video stream");
        }
        ComPtr<IMFMediaType> videoIn;
        MFCreateMediaType(&videoIn);
        videoIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        videoIn->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        videoIn->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(videoIn.Get(), MF_MT_FRAME_SIZE,
                           static_cast<UINT32>(outWidth),
                           static_cast<UINT32>(outHeight));
        MFSetAttributeRatio(videoIn.Get(), MF_MT_FRAME_RATE,
                            static_cast<UINT32>(fpsInt), 1);
        MFSetAttributeRatio(videoIn.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        if (FAILED(
                writer->SetInputMediaType(videoStream, videoIn.Get(), nullptr)))
        {
            return std::unexpected("cannot set output video input format");
        }
        DWORD audioStream = 0;
        bool withAudio = false;
        if (audioReader) {
            ComPtr<IMFMediaType> audioOut;
            ComPtr<IMFMediaType> audioIn;
            if (SUCCEEDED(MFCreateMediaType(&audioOut)) && audioOut &&
                SUCCEEDED(MFCreateMediaType(&audioIn)) && audioIn)
            {
                audioOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                audioOut->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
                audioOut->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                audioOut->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kAudioRate);
                audioOut->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, kAudioChannels);
                audioOut->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16000);
                audioOut->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION,
                                    0x29);
                audioIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                audioIn->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
                audioIn->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                audioIn->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kAudioRate);
                audioIn->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, kAudioChannels);
                audioIn->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT,
                                   kAudioChannels * 2);
                audioIn->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,
                                   kAudioRate * kAudioChannels * 2);
                if (SUCCEEDED(
                        writer->AddStream(audioOut.Get(), &audioStream)) &&
                    SUCCEEDED(writer->SetInputMediaType(
                        audioStream, audioIn.Get(), nullptr)))
                {
                    withAudio = true;
                }
            }
            if (!withAudio) {
                audioReader.Reset();
            }
        }
        if (FAILED(writer->BeginWriting())) {
            return std::unexpected("cannot start writing edited MP4");
        }

        GdiSubtitleCanvas subtitleCanvas(outWidth, outHeight);
        double outputBaseMs = 0.0;
        double lastProgress = -1.0;
        std::int64_t writtenFrames = 0;
        LONGLONG lastVideoTimestamp = -1;
        LONGLONG lastAudioTimestamp = -1;
        const LONGLONG frameDuration = 10000000LL / fpsInt;
        bool exportFailed = false;
        std::string exportError;
        for (const auto &segment : segments) {
            if (!seekReader(videoState.reader.Get(), segment.startMs)) {
                exportFailed = true;
                exportError = "cannot seek input video";
                break;
            }
            const bool audioSeekOk =
                withAudio && seekReader(audioReader.Get(), segment.startMs);
            NextVideoFrame videoFrame;
            bool videoEof = false;
            bool haveVideo =
                readNextVideoFrame(videoState, segment.startMs, segment.endMs,
                                   videoFrame, videoEof);
            NextAudioChunk audioChunk;
            bool audioEof = false;
            bool haveAudio =
                withAudio && audioSeekOk &&
                readNextAudioChunk(audioReader.Get(), segment.startMs,
                                   segment.endMs, audioChunk, audioEof);
            const double segmentLength = segment.endMs - segment.startMs;
            while (haveVideo || haveAudio) {
                if (haveVideo && (!haveAudio || videoFrame.relativeMs <=
                                                    audioChunk.relativeMs))
                {
                    const std::string subtitle =
                        activeSubtitle(options, videoFrame.originalMs);
                    if (options.burnSubtitles && !subtitle.empty() &&
                        subtitleCanvas.valid())
                    {
                        subtitleCanvas.drawSubtitle(videoFrame.image, subtitle);
                    }
                    const DWORD rowBytes =
                        static_cast<DWORD>(videoFrame.image.width) * 4;
                    const DWORD imageBytes =
                        rowBytes * static_cast<DWORD>(videoFrame.image.height);
                    ComPtr<IMFMediaBuffer> buffer;
                    if (FAILED(MFCreateMemoryBuffer(imageBytes, &buffer)) ||
                        !buffer)
                    {
                        exportFailed = true;
                        exportError = "cannot allocate output video buffer";
                        break;
                    }
                    BYTE *destination = nullptr;
                    if (FAILED(buffer->Lock(&destination, nullptr, nullptr))) {
                        exportFailed = true;
                        exportError = "cannot lock output video buffer";
                        break;
                    }
                    for (int row = 0; row < videoFrame.image.height; ++row) {
                        const auto *source =
                            videoFrame.image.pixels.data() +
                            static_cast<std::size_t>(videoFrame.image.height -
                                                     1 - row) *
                                videoFrame.image.stride;
                        std::memcpy(destination +
                                        static_cast<std::size_t>(row) *
                                            rowBytes,
                                    source, rowBytes);
                    }
                    buffer->Unlock();
                    buffer->SetCurrentLength(imageBytes);
                    ComPtr<IMFSample> sample;
                    MFCreateSample(&sample);
                    sample->AddBuffer(buffer.Get());
                    const double outputTimeMs =
                        outputBaseMs + videoFrame.relativeMs;
                    LONGLONG timestamp =
                        static_cast<LONGLONG>(outputTimeMs * 10000.0);
                    if (timestamp <= lastVideoTimestamp) {
                        timestamp = lastVideoTimestamp + 1;
                    }
                    lastVideoTimestamp = timestamp;
                    sample->SetSampleTime(timestamp);
                    sample->SetSampleDuration(frameDuration);
                    if (FAILED(writer->WriteSample(videoStream, sample.Get())))
                    {
                        exportFailed = true;
                        exportError = "cannot write output video frame";
                        break;
                    }
                    ++writtenFrames;
                    const double progress = std::clamp(
                        (outputBaseMs + videoFrame.relativeMs) / totalRange,
                        0.0, 1.0);
                    if (options.onProgress && progress != lastProgress) {
                        lastProgress = progress;
                        options.onProgress(progress);
                    }
                    haveVideo =
                        readNextVideoFrame(videoState, segment.startMs,
                                           segment.endMs, videoFrame, videoEof);
                }
                else if (haveAudio) {
                    const DWORD byteCount =
                        static_cast<DWORD>(audioChunk.samples.size()) *
                        sizeof(std::int16_t);
                    ComPtr<IMFMediaBuffer> buffer;
                    if (FAILED(MFCreateMemoryBuffer(byteCount, &buffer)) ||
                        !buffer)
                    {
                        exportFailed = true;
                        exportError = "cannot allocate output audio buffer";
                        break;
                    }
                    BYTE *destination = nullptr;
                    if (FAILED(buffer->Lock(&destination, nullptr, nullptr))) {
                        exportFailed = true;
                        exportError = "cannot lock output audio buffer";
                        break;
                    }
                    std::memcpy(destination, audioChunk.samples.data(),
                                byteCount);
                    buffer->Unlock();
                    buffer->SetCurrentLength(byteCount);
                    ComPtr<IMFSample> sample;
                    MFCreateSample(&sample);
                    sample->AddBuffer(buffer.Get());
                    const LONGLONG duration =
                        static_cast<LONGLONG>(audioChunk.frames) * 10000000LL /
                        kAudioRate;
                    double outputTimeMs = outputBaseMs + audioChunk.relativeMs;
                    LONGLONG timestamp =
                        static_cast<LONGLONG>(outputTimeMs * 10000.0);
                    if (timestamp <= lastAudioTimestamp) {
                        timestamp = lastAudioTimestamp + 1;
                    }
                    lastAudioTimestamp = timestamp;
                    sample->SetSampleTime(timestamp);
                    sample->SetSampleDuration(duration);
                    if (FAILED(writer->WriteSample(audioStream, sample.Get())))
                    {
                        exportFailed = true;
                        exportError = "cannot write output audio sample";
                        break;
                    }
                    haveAudio =
                        readNextAudioChunk(audioReader.Get(), segment.startMs,
                                           segment.endMs, audioChunk, audioEof);
                }
                else {
                    break;
                }
            }
            if (exportFailed) {
                break;
            }
            outputBaseMs += segmentLength;
        }
        if (exportFailed) {
            writer->Finalize();
            std::filesystem::remove(output, ec);
            return std::unexpected(exportError);
        }
        if (writtenFrames == 0) {
            writer->Finalize();
            std::filesystem::remove(output, ec);
            return std::unexpected("no video frames in selected range");
        }
        hr = writer->Finalize();
        if (FAILED(hr)) {
            std::filesystem::remove(output, ec);
            return std::unexpected("cannot finalize edited MP4");
        }
        if (options.onProgress) {
            options.onProgress(1.0);
        }
        return {};
    }
};
} // namespace

std::unique_ptr<VideoEditor> createVideoEditor()
{
    return std::make_unique<WindowsVideoEditor>();
}

std::expected<std::optional<std::filesystem::path>, std::string>
openVideoFileDialog(std::string_view dialogTitle)
{
    const HRESULT initResult = CoInitializeEx(
        nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool shouldUninitialize = SUCCEEDED(initResult);

    struct ComGuard
    {
        bool active = false;

        ~ComGuard()
        {
            if (active) {
                CoUninitialize();
            }
        }
    } comGuard{shouldUninitialize};

    ComPtr<IFileOpenDialog> dialog;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr,
                                  CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (FAILED(hr) || !dialog) {
        return std::unexpected("cannot create open dialog");
    }
    DWORD options = 0;
    if (SUCCEEDED(dialog->GetOptions(&options))) {
        dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST |
                           FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
    }
    if (!dialogTitle.empty()) {
        dialog->SetTitle(utf8ToWide(dialogTitle).c_str());
    }
    const COMDLG_FILTERSPEC fileTypes[] = {
        {L"视频文件 (*.mp4;*.mov;*.m4v;*.avi;*.mkv;*.wmv)",
         L"*.mp4;*.mov;*.m4v;*.avi;*.mkv;*.wmv"},
        {L"所有文件 (*.*)", L"*.*"},
    };
    dialog->SetFileTypes(2, fileTypes);
    dialog->SetFileTypeIndex(1);
    HWND owner = GetActiveWindow();
    if (!owner) {
        const HWND foreground = GetForegroundWindow();
        DWORD processId = 0;
        if (foreground) {
            GetWindowThreadProcessId(foreground, &processId);
        }
        if (processId == GetCurrentProcessId()) {
            owner = foreground;
        }
    }
    hr = dialog->Show(owner);
    if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        return std::optional<std::filesystem::path>{};
    }
    if (FAILED(hr)) {
        return std::unexpected("open dialog failed");
    }
    ComPtr<IShellItem> result;
    hr = dialog->GetResult(&result);
    if (FAILED(hr) || !result) {
        return std::unexpected("open dialog returned no file");
    }
    PWSTR pathText = nullptr;
    hr = result->GetDisplayName(SIGDN_FILESYSPATH, &pathText);
    if (FAILED(hr) || !pathText) {
        return std::unexpected("open dialog returned no path");
    }
    std::filesystem::path path(pathText);
    CoTaskMemFree(pathText);
    return std::optional<std::filesystem::path>{std::move(path)};
}
} // namespace zenny::core
