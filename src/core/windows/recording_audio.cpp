#include "../recording_audio.h"

#include "../recording_options.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <expected>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <windows.h>
#include <wrl/client.h>

namespace zenny::core
{
namespace
{
using Microsoft::WRL::ComPtr;

constexpr int kSampleRate = 48000;
constexpr int kChannels = 2;

struct CaptureStream
{
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    bool initialized = false;

    bool init(EDataFlow flow, DWORD flags)
    {
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
                                      CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
        if (FAILED(hr) || !enumerator) {
            return false;
        }
        hr = enumerator->GetDefaultAudioEndpoint(flow, eConsole, &device);
        if (FAILED(hr) || !device) {
            return false;
        }
        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                              reinterpret_cast<void **>(client.GetAddressOf()));
        if (FAILED(hr) || !client) {
            return false;
        }
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_PCM;
        format.nChannels = static_cast<WORD>(kChannels);
        format.nSamplesPerSec = kSampleRate;
        format.wBitsPerSample = 16;
        format.nBlockAlign =
            static_cast<WORD>(format.nChannels * format.wBitsPerSample / 8);
        format.nAvgBytesPerSec =
            format.nSamplesPerSec * static_cast<DWORD>(format.nBlockAlign);
        format.cbSize = 0;
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 1000000, 0,
                                &format, nullptr);
        if (FAILED(hr)) {
            return false;
        }
        hr = client->GetService(
            __uuidof(IAudioCaptureClient),
            reinterpret_cast<void **>(capture.GetAddressOf()));
        if (FAILED(hr) || !capture) {
            return false;
        }
        hr = client->Start();
        if (FAILED(hr)) {
            return false;
        }
        initialized = true;
        return true;
    }

    void read(std::vector<std::int16_t> &out)
    {
        if (!capture) {
            return;
        }
        out.clear();
        UINT32 packetFrames = 0;
        while (SUCCEEDED(capture->GetNextPacketSize(&packetFrames)) &&
               packetFrames > 0)
        {
            BYTE *data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (FAILED(capture->GetBuffer(&data, &frames, &flags, nullptr,
                                          nullptr)))
            {
                break;
            }
            if (frames > 0) {
                const std::size_t sampleCount =
                    static_cast<std::size_t>(frames) * kChannels;
                const std::size_t oldSize = out.size();
                out.resize(oldSize + sampleCount);
                if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || !data) {
                    std::fill(out.begin() +
                                  static_cast<std::ptrdiff_t>(oldSize),
                              out.end(), std::int16_t{0});
                }
                else {
                    std::memcpy(out.data() + oldSize, data,
                                sampleCount * sizeof(std::int16_t));
                }
            }
            capture->ReleaseBuffer(frames);
        }
    }

    void stop()
    {
        if (client) {
            client->Stop();
        }
        initialized = false;
    }
};

class WindowsRecordingAudioCapture final : public RecordingAudioCapture
{
public:
    ~WindowsRecordingAudioCapture() override
    {
        stop();
    }

    std::expected<void, std::string> start(RecordingAudioSource source,
                                           Samples onSamples) override
    {
        stop();
        if (source == RecordingAudioSource::None || !onSamples) {
            return {};
        }
        m_stop.store(false);
        auto ready = std::make_shared<std::promise<std::string>>();
        auto future = ready->get_future();
        m_thread = std::thread(
            [this, source, onSamples = std::move(onSamples), ready]() mutable {
                run(source, std::move(onSamples), std::move(ready));
            });
        const std::string error = future.get();
        if (!error.empty()) {
            m_stop.store(true);
            if (m_thread.joinable()) {
                m_thread.join();
            }
            return std::unexpected(error);
        }
        return {};
    }

    void stop() override
    {
        m_stop.store(true);
        if (m_thread.joinable()) {
            m_thread.join();
        }
    }

private:
    void run(RecordingAudioSource source, Samples onSamples,
             std::shared_ptr<std::promise<std::string>> ready)
    {
        const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool shouldUninitialize = SUCCEEDED(comResult);

        struct ComGuard
        {
            bool active = false;

            ~ComGuard()
            {
                if (active) {
                    CoUninitialize();
                }
            }
        } guard{shouldUninitialize};

        const bool wantSystem =
            source == RecordingAudioSource::System ||
            source == RecordingAudioSource::SystemAndMicrophone;
        const bool wantMicrophone =
            source == RecordingAudioSource::Microphone ||
            source == RecordingAudioSource::SystemAndMicrophone;
        constexpr DWORD kConvertFlags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                        AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        CaptureStream system;
        CaptureStream microphone;
        const bool hasSystem =
            wantSystem &&
            system.init(eRender, kConvertFlags | AUDCLNT_STREAMFLAGS_LOOPBACK);
        const bool hasMicrophone =
            wantMicrophone && microphone.init(eCapture, kConvertFlags);
        if (!hasSystem && !hasMicrophone) {
            ready->set_value("cannot start audio capture");
            if (hasSystem) {
                system.stop();
            }
            if (hasMicrophone) {
                microphone.stop();
            }
            return;
        }
        if (wantSystem && !hasSystem) {
            // System loopback unavailable; continue with microphone if any.
        }
        ready->set_value({});

        std::vector<std::int16_t> systemPcm;
        std::vector<std::int16_t> micPcm;
        std::vector<std::int16_t> mixed;
        std::vector<std::int16_t> silence;
        while (!m_stop.load()) {
            if (hasSystem) {
                system.read(systemPcm);
            }
            if (hasMicrophone) {
                microphone.read(micPcm);
            }
            if (hasSystem && hasMicrophone) {
                const std::size_t frames =
                    std::min(systemPcm.size(), micPcm.size()) / kChannels;
                if (frames > 0) {
                    mixed.resize(frames * kChannels);
                    for (std::size_t i = 0; i < mixed.size(); ++i) {
                        const int sum = static_cast<int>(systemPcm[i]) +
                                        static_cast<int>(micPcm[i]);
                        mixed[i] = static_cast<std::int16_t>(
                            std::clamp(sum, -32768, 32767));
                    }
                    systemPcm.erase(
                        systemPcm.begin(),
                        systemPcm.begin() +
                            static_cast<std::ptrdiff_t>(frames * kChannels));
                    micPcm.erase(micPcm.begin(),
                                 micPcm.begin() + static_cast<std::ptrdiff_t>(
                                                      frames * kChannels));
                    onSamples(mixed);
                }
            }
            else if (hasSystem && !systemPcm.empty()) {
                onSamples(systemPcm);
            }
            else if (hasMicrophone && !micPcm.empty()) {
                onSamples(micPcm);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (hasSystem) {
            system.stop();
        }
        if (hasMicrophone) {
            microphone.stop();
        }
    }

    std::thread m_thread;
    std::atomic_bool m_stop{false};
};

class NullRecordingAudioCapture final : public RecordingAudioCapture
{
public:
    std::expected<void, std::string> start(RecordingAudioSource,
                                           Samples) override
    {
        return {};
    }

    void stop() override
    {
    }
};
} // namespace

std::unique_ptr<RecordingAudioCapture> createRecordingAudioCapture()
{
    return std::make_unique<WindowsRecordingAudioCapture>();
}
} // namespace zenny::core
