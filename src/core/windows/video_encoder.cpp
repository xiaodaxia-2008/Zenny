#include "../video_encoder.h"

#include "../app_data_dir.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <shlobj.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

namespace zenny::core
{
namespace
{
using Microsoft::WRL::ComPtr;

std::filesystem::path recordingDirectory()
{
    PWSTR videos = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &videos)) &&
        videos)
    {
        std::filesystem::path directory =
            std::filesystem::path(videos) / "ZenVoxRecordings";
        CoTaskMemFree(videos);
        return directory;
    }
    if (videos) {
        CoTaskMemFree(videos);
    }
    return appDataDir() / "recordings";
}

class MediaFoundationEncoder final : public VideoEncoder
{
public:
    ~MediaFoundationEncoder() override
    {
        cancel();
    }

    std::expected<void, std::string>
    start(const RecordingConfig &config) override
    {
        if (m_started) {
            return std::unexpected("MP4 encoder already started");
        }
        if (config.width <= 0 || config.height <= 0 ||
            (config.width % 2) != 0 || (config.height % 2) != 0 ||
            config.fps <= 0 || config.outputPath.empty())
        {
            return std::unexpected("invalid MP4 recording configuration");
        }
        std::error_code ec;
        const auto parent = config.outputPath.parent_path();
        if (!parent.empty()) {
            std::filesystem::create_directories(parent, ec);
            if (ec) {
                return std::unexpected("cannot create recording directory: " +
                                       ec.message());
            }
        }

        const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(comResult)) {
            m_comInitialized = true;
        }
        else if (comResult != RPC_E_CHANGED_MODE) {
            return std::unexpected("cannot initialize COM for MP4 encoder");
        }
        if (FAILED(MFStartup(MF_VERSION))) {
            resetCom();
            return std::unexpected("cannot initialize Media Foundation");
        }
        m_mfStarted = true;

        const auto fail =
            [&](std::string message) -> std::expected<void, std::string> {
            reset();
            return std::unexpected(std::move(message));
        };

        if (FAILED(MFCreateSinkWriterFromURL(config.outputPath.c_str(), nullptr,
                                             nullptr, &m_writer)) ||
            !m_writer)
        {
            return fail("cannot create Media Foundation sink writer");
        }

        ComPtr<IMFMediaType> outputType;
        if (FAILED(MFCreateMediaType(&outputType)) || !outputType) {
            return fail("cannot create output media type");
        }
        outputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        outputType->SetGUID(MF_MT_SUBTYPE, config.codec == RecordingCodec::H265
                                               ? MFVideoFormat_HEVC
                                               : MFVideoFormat_H264);
        MFSetAttributeSize(outputType.Get(), MF_MT_FRAME_SIZE,
                           static_cast<UINT32>(config.width),
                           static_cast<UINT32>(config.height));
        MFSetAttributeRatio(outputType.Get(), MF_MT_FRAME_RATE,
                            static_cast<UINT32>(config.fps), 1);
        MFSetAttributeRatio(outputType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        outputType->SetUINT32(MF_MT_INTERLACE_MODE,
                              MFVideoInterlace_Progressive);
        const uint64_t estimatedBitrate =
            static_cast<std::uint64_t>(config.width) *
            static_cast<std::uint64_t>(config.height) *
            static_cast<std::uint64_t>(config.fps) / 12ULL;
        const DWORD bitrate =
            config.bitrateKbps > 0
                ? static_cast<DWORD>(std::clamp<std::uint64_t>(
                      static_cast<std::uint64_t>(config.bitrateKbps) * 1000ULL,
                      300000ULL, 50000000ULL))
                : static_cast<DWORD>(std::clamp<std::uint64_t>(
                      estimatedBitrate, 1000000ULL, 12000000ULL));
        outputType->SetUINT32(MF_MT_AVG_BITRATE, bitrate);

        if (FAILED(m_writer->AddStream(outputType.Get(), &m_streamIndex))) {
            return fail("cannot add MP4 video output stream");
        }

        ComPtr<IMFMediaType> inputType;
        if (FAILED(MFCreateMediaType(&inputType)) || !inputType) {
            return fail("cannot create input media type");
        }
        inputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        inputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        inputType->SetUINT32(MF_MT_INTERLACE_MODE,
                             MFVideoInterlace_Progressive);
        MFSetAttributeSize(inputType.Get(), MF_MT_FRAME_SIZE,
                           static_cast<UINT32>(config.width),
                           static_cast<UINT32>(config.height));
        MFSetAttributeRatio(inputType.Get(), MF_MT_FRAME_RATE,
                            static_cast<UINT32>(config.fps), 1);
        MFSetAttributeRatio(inputType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        if (FAILED(m_writer->SetInputMediaType(m_streamIndex, inputType.Get(),
                                               nullptr)))
        {
            return fail("cannot set RGB32 input media type");
        }
        if (config.audioEnabled) {
            ComPtr<IMFMediaType> audioOutput;
            if (FAILED(MFCreateMediaType(&audioOutput)) || !audioOutput) {
                return fail("cannot create AAC output media type");
            }
            audioOutput->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            audioOutput->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
            audioOutput->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            audioOutput->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,
                                   static_cast<UINT32>(config.audioSampleRate));
            audioOutput->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,
                                   static_cast<UINT32>(config.audioChannels));
            audioOutput->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16000);
            audioOutput->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION,
                                   0x29);
            if (FAILED(m_writer->AddStream(audioOutput.Get(),
                                           &m_audioStreamIndex)))
            {
                return fail("cannot add AAC audio output stream");
            }
            ComPtr<IMFMediaType> audioInput;
            if (FAILED(MFCreateMediaType(&audioInput)) || !audioInput) {
                return fail("cannot create PCM input media type");
            }
            audioInput->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            audioInput->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
            audioInput->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            audioInput->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,
                                  static_cast<UINT32>(config.audioSampleRate));
            audioInput->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,
                                  static_cast<UINT32>(config.audioChannels));
            audioInput->SetUINT32(
                MF_MT_AUDIO_BLOCK_ALIGNMENT,
                static_cast<UINT32>(config.audioChannels * 2));
            audioInput->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,
                                  static_cast<UINT32>(config.audioSampleRate *
                                                      config.audioChannels *
                                                      2));
            if (FAILED(m_writer->SetInputMediaType(m_audioStreamIndex,
                                                   audioInput.Get(), nullptr)))
            {
                return fail("cannot set PCM audio input media type");
            }
            m_audioStream = true;
        }
        if (FAILED(m_writer->BeginWriting())) {
            return fail("cannot begin MP4 writing");
        }
        m_config = config;
        m_frameIndex = 0;
        m_started = true;
        return {};
    }

    std::expected<void, std::string>
    writeFrame(const RecordedFrame &frame) override
    {
        if (!m_started || !m_writer) {
            return std::unexpected("MP4 encoder is not started");
        }
        if (!frame.pixels || frame.width != m_config.width ||
            frame.height != m_config.height || frame.stride < frame.width * 4)
        {
            return std::unexpected("invalid MP4 frame");
        }
        const DWORD rowBytes = static_cast<DWORD>(frame.width) * 4;
        const DWORD imageBytes = rowBytes * static_cast<DWORD>(frame.height);
        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(MFCreateMemoryBuffer(imageBytes, &buffer)) || !buffer) {
            return std::unexpected("cannot allocate MP4 frame buffer");
        }
        BYTE *destination = nullptr;
        if (FAILED(buffer->Lock(&destination, nullptr, nullptr))) {
            return std::unexpected("cannot lock MP4 frame buffer");
        }
        // Media Foundation RGB32 expects bottom-up rows.
        for (int row = 0; row < frame.height; ++row) {
            const auto *source =
                frame.pixels +
                static_cast<std::size_t>(frame.height - 1 - row) * frame.stride;
            std::memcpy(destination + static_cast<std::size_t>(row) * rowBytes,
                        source, rowBytes);
        }
        buffer->Unlock();
        buffer->SetCurrentLength(imageBytes);

        ComPtr<IMFSample> sample;
        if (FAILED(MFCreateSample(&sample)) || !sample) {
            return std::unexpected("cannot allocate MP4 sample");
        }
        sample->AddBuffer(buffer.Get());
        const LONGLONG duration =
            static_cast<LONGLONG>(10000000LL / std::max(1, m_config.fps));
        const LONGLONG timestamp = m_frameIndex * duration;
        sample->SetSampleTime(timestamp);
        sample->SetSampleDuration(duration);
        if (FAILED(m_writer->WriteSample(m_streamIndex, sample.Get()))) {
            return std::unexpected("cannot write MP4 frame");
        }
        ++m_frameIndex;
        return {};
    }

    std::expected<void, std::string>
    writeAudio(const RecordedAudio &audio) override
    {
        if (!m_started || !m_writer) {
            return std::unexpected("MP4 encoder is not started");
        }
        if (!m_audioStream) {
            return {};
        }
        if (!audio.samples || audio.frames <= 0 || audio.channels <= 0 ||
            audio.sampleRate <= 0)
        {
            return {};
        }
        const DWORD bytesPerSample = 2;
        const DWORD byteCount = static_cast<DWORD>(audio.frames) *
                                static_cast<DWORD>(audio.channels) *
                                bytesPerSample;
        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(MFCreateMemoryBuffer(byteCount, &buffer)) || !buffer) {
            return std::unexpected("cannot allocate MP4 audio buffer");
        }
        BYTE *destination = nullptr;
        if (FAILED(buffer->Lock(&destination, nullptr, nullptr))) {
            return std::unexpected("cannot lock MP4 audio buffer");
        }
        std::memcpy(destination, audio.samples, byteCount);
        buffer->Unlock();
        buffer->SetCurrentLength(byteCount);
        ComPtr<IMFSample> sample;
        if (FAILED(MFCreateSample(&sample)) || !sample) {
            return std::unexpected("cannot allocate MP4 audio sample");
        }
        sample->AddBuffer(buffer.Get());
        const LONGLONG duration = static_cast<LONGLONG>(audio.frames) *
                                  10000000LL / std::max(1, audio.sampleRate);
        const LONGLONG timestamp = audio.timestampMs * 10000LL;
        sample->SetSampleTime(timestamp);
        sample->SetSampleDuration(duration);
        if (FAILED(m_writer->WriteSample(m_audioStreamIndex, sample.Get()))) {
            return std::unexpected("cannot write MP4 audio frame");
        }
        return {};
    }

    std::expected<void, std::string> finish() override
    {
        if (!m_started || !m_writer) {
            return std::unexpected("MP4 encoder is not started");
        }
        if (m_frameIndex == 0) {
            cancel();
            return std::unexpected("MP4 contains no frames");
        }
        m_started = false;
        const HRESULT result = m_writer->Finalize();
        reset();
        if (FAILED(result)) {
            std::error_code ec;
            std::filesystem::remove(m_config.outputPath, ec);
            m_config.outputPath.clear();
            return std::unexpected("cannot finalize MP4 file");
        }
        m_config.outputPath.clear();
        return {};
    }

    void cancel() override
    {
        m_started = false;
        reset();
        if (!m_config.outputPath.empty()) {
            std::error_code ec;
            std::filesystem::remove(m_config.outputPath, ec);
            m_config.outputPath.clear();
        }
    }

private:
    void reset()
    {
        m_audioStream = false;
        m_audioStreamIndex = 0;
        if (m_writer) {
            m_writer.Reset();
        }
        if (m_mfStarted) {
            MFShutdown();
            m_mfStarted = false;
        }
        resetCom();
    }

    void resetCom()
    {
        if (m_comInitialized) {
            CoUninitialize();
            m_comInitialized = false;
        }
    }

    RecordingConfig m_config;
    ComPtr<IMFSinkWriter> m_writer;
    DWORD m_streamIndex = 0;
    DWORD m_audioStreamIndex = 0;
    bool m_audioStream = false;
    std::int64_t m_frameIndex = 0;
    bool m_started = false;
    bool m_comInitialized = false;
    bool m_mfStarted = false;
};
} // namespace

std::unique_ptr<VideoEncoder> createMp4Encoder()
{
    return std::make_unique<MediaFoundationEncoder>();
}

std::expected<std::filesystem::path, std::string>
defaultRecordingPath(RecordingFormat format)
{
    const auto directory = recordingDirectory();
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec) {
        return std::unexpected("cannot create recording directory: " +
                               ec.message());
    }
    SYSTEMTIME time{};
    GetLocalTime(&time);
    char name[80]{};
    std::snprintf(name, sizeof(name),
                  "zenvox_recording_%04u%02u%02u_%02u%02u%02u_%03u", time.wYear,
                  time.wMonth, time.wDay, time.wHour, time.wMinute,
                  time.wSecond, time.wMilliseconds);
    const char *extension = format == RecordingFormat::Gif ? ".gif" : ".mp4";
    std::filesystem::path path = directory / (std::string(name) + extension);
    int suffix = 1;
    while (std::filesystem::exists(path, ec)) {
        path = directory /
               (std::string(name) + "_" + std::to_string(suffix++) + extension);
    }
    return path;
}
} // namespace zenny::core
