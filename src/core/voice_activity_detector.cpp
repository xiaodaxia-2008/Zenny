#include "voice_activity_detector.h"

#include <sherpa-onnx/c-api/c-api.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>

namespace zenny::core
{
namespace
{
std::string utf8PathString(const std::filesystem::path &path)
{
    const auto u8 = path.u8string();
    return std::string(reinterpret_cast<const char *>(u8.data()), u8.size());
}

float computeRms(std::span<const std::int16_t> samples)
{
    if (samples.empty()) {
        return 0.0f;
    }
    double sumSq = 0.0;
    for (const auto sample : samples) {
        const double normalized = static_cast<double>(sample) / 32768.0;
        sumSq += normalized * normalized;
    }
    return static_cast<float>(
        std::sqrt(sumSq / static_cast<double>(samples.size())));
}
} // namespace

struct VoiceActivityDetector::Impl
{
    VadConfig config;
    const SherpaOnnxVoiceActivityDetector *silero = nullptr;
    std::vector<float> sileroBuffer;

    // Energy VAD & pre-roll state
    int frameSamples = 320; // 20 ms at 16 kHz
    std::size_t preRollMaxSamples = 4000;
    std::size_t minSpeechSamples = 3200;
    std::size_t endSilenceSamples = 14400;
    std::size_t maxUtteranceSamples = 480000;

    std::vector<std::int16_t> pendingFrame;
    std::deque<std::int16_t> preRoll;
    std::vector<std::int16_t> utterance;
    std::size_t silenceRun = 0;
    float noiseFloor = 0.004f;
    std::atomic<bool> speaking{false};
    std::atomic<float> level{0.0f};

    explicit Impl(VadConfig cfg) : config(std::move(cfg))
    {
        if (config.sampleRate <= 0) {
            config.sampleRate = 16000;
        }
        frameSamples = std::max(160, config.sampleRate / 50); // 20 ms
        preRollMaxSamples = static_cast<std::size_t>(
            std::max(0, config.sampleRate * config.preRollMs / 1000));
        minSpeechSamples = static_cast<std::size_t>(std::max(
            frameSamples, config.sampleRate * config.minSpeechMs / 1000));
        endSilenceSamples = static_cast<std::size_t>(std::max(
            frameSamples, config.sampleRate * config.endSilenceMs / 1000));
        maxUtteranceSamples = std::max<std::size_t>(
            minSpeechSamples,
            static_cast<std::size_t>(config.sampleRate) *
                static_cast<std::size_t>(config.maxUtteranceMs) / 1000);

        if (config.sampleRate == 16000 && config.sileroModelPath) {
            std::error_code ec;
            if (std::filesystem::is_regular_file(*config.sileroModelPath, ec)) {
                const std::string modelPath =
                    utf8PathString(*config.sileroModelPath);
                SherpaOnnxVadModelConfig vadCfg{};
                vadCfg.silero_vad.model = modelPath.c_str();
                vadCfg.silero_vad.threshold = config.sileroThreshold;
                vadCfg.silero_vad.min_silence_duration =
                    static_cast<float>(config.endSilenceMs) / 1000.0f;
                vadCfg.silero_vad.min_speech_duration =
                    static_cast<float>(config.minSpeechMs) / 1000.0f;
                vadCfg.silero_vad.window_size = 512;
                vadCfg.silero_vad.max_speech_duration =
                    static_cast<float>(config.maxUtteranceMs) / 1000.0f;
                vadCfg.sample_rate = 16000;
                vadCfg.num_threads = 1;
                vadCfg.provider = "cpu";
                silero = SherpaOnnxCreateVoiceActivityDetector(&vadCfg, 30.0f);
                if (silero) {
                    spdlog::info("[voice-chat] Using Silero VAD: {}",
                                 modelPath);
                }
            }
        }
        if (!silero) {
            spdlog::info("[voice-chat] Using adaptive RMS energy VAD");
        }
    }

    ~Impl()
    {
        if (silero) {
            SherpaOnnxDestroyVoiceActivityDetector(silero);
            silero = nullptr;
        }
    }

    void reset()
    {
        if (silero) {
            SherpaOnnxVoiceActivityDetectorReset(silero);
        }
        sileroBuffer.clear();
        pendingFrame.clear();
        preRoll.clear();
        utterance.clear();
        silenceRun = 0;
        speaking.store(false, std::memory_order_relaxed);
        level.store(0.0f, std::memory_order_relaxed);
    }

    std::vector<std::vector<std::int16_t>>
    acceptSilero(std::span<const std::int16_t> samples)
    {
        std::vector<std::vector<std::int16_t>> completed;
        sileroBuffer.reserve(sileroBuffer.size() + samples.size());
        for (const auto sample : samples) {
            sileroBuffer.push_back(static_cast<float>(sample) / 32768.0f);
        }
        constexpr std::size_t kWindow = 512;
        std::size_t offset = 0;
        while (offset + kWindow <= sileroBuffer.size()) {
            SherpaOnnxVoiceActivityDetectorAcceptWaveform(
                silero, sileroBuffer.data() + offset,
                static_cast<std::int32_t>(kWindow));
            offset += kWindow;
            while (!SherpaOnnxVoiceActivityDetectorEmpty(silero)) {
                const auto *seg = SherpaOnnxVoiceActivityDetectorFront(silero);
                if (seg && seg->samples && seg->n > 0) {
                    std::vector<std::int16_t> pcm;
                    pcm.reserve(static_cast<std::size_t>(seg->n));
                    for (std::int32_t i = 0; i < seg->n; ++i) {
                        const float clamped =
                            std::clamp(seg->samples[i], -1.0f, 1.0f);
                        pcm.push_back(
                            static_cast<std::int16_t>(clamped * 32767.0f));
                    }
                    if (pcm.size() >= minSpeechSamples) {
                        completed.push_back(std::move(pcm));
                    }
                }
                SherpaOnnxVoiceActivityDetectorPop(silero);
            }
        }
        if (offset > 0) {
            sileroBuffer.erase(sileroBuffer.begin(),
                               sileroBuffer.begin() +
                                   static_cast<std::ptrdiff_t>(offset));
        }
        speaking.store(SherpaOnnxVoiceActivityDetectorDetected(silero) != 0,
                       std::memory_order_relaxed);
        return completed;
    }

    void pushPreRoll(std::span<const std::int16_t> frame)
    {
        for (const auto sample : frame) {
            preRoll.push_back(sample);
        }
        while (preRoll.size() > preRollMaxSamples) {
            preRoll.pop_front();
        }
    }

    std::vector<std::vector<std::int16_t>>
    acceptEnergy(std::span<const std::int16_t> samples)
    {
        std::vector<std::vector<std::int16_t>> completed;
        pendingFrame.insert(pendingFrame.end(), samples.begin(), samples.end());
        std::size_t offset = 0;
        const auto step = static_cast<std::size_t>(frameSamples);
        while (offset + step <= pendingFrame.size()) {
            const std::span<const std::int16_t> frame(
                pendingFrame.data() + offset, step);
            offset += step;
            const float rms = computeRms(frame);
            const float threshold =
                std::max(config.energyThreshold, noiseFloor * 3.0f);
            const bool voiced = (rms >= threshold);
            if (!speaking.load(std::memory_order_relaxed)) {
                if (voiced) {
                    speaking.store(true, std::memory_order_relaxed);
                    utterance.clear();
                    utterance.insert(utterance.end(), preRoll.begin(),
                                     preRoll.end());
                    utterance.insert(utterance.end(), frame.begin(),
                                     frame.end());
                    preRoll.clear();
                    silenceRun = 0;
                }
                else {
                    // Track ambient room noise slowly when idle.
                    noiseFloor = noiseFloor * 0.96f + rms * 0.04f;
                    noiseFloor = std::clamp(noiseFloor, 0.001f, 0.02f);
                    pushPreRoll(frame);
                }
            }
            else {
                utterance.insert(utterance.end(), frame.begin(), frame.end());
                if (voiced) {
                    silenceRun = 0;
                }
                else {
                    silenceRun += step;
                }
                const bool endedBySilence = silenceRun >= endSilenceSamples;
                const bool endedByLimit =
                    utterance.size() >= maxUtteranceSamples;
                if (endedBySilence || endedByLimit) {
                    if (endedBySilence && utterance.size() > silenceRun) {
                        const std::size_t keep =
                            utterance.size() - silenceRun +
                            std::min<std::size_t>(silenceRun,
                                                  static_cast<std::size_t>(
                                                      config.sampleRate / 5));
                        utterance.resize(std::min(keep, utterance.size()));
                    }
                    if (utterance.size() >= minSpeechSamples) {
                        completed.push_back(std::move(utterance));
                    }
                    utterance.clear();
                    silenceRun = 0;
                    speaking.store(false, std::memory_order_relaxed);
                }
            }
        }
        if (offset > 0) {
            pendingFrame.erase(pendingFrame.begin(),
                               pendingFrame.begin() +
                                   static_cast<std::ptrdiff_t>(offset));
        }
        return completed;
    }
};

VoiceActivityDetector::VoiceActivityDetector(VadConfig config)
    : m_impl(std::make_unique<Impl>(std::move(config)))
{
}

VoiceActivityDetector::~VoiceActivityDetector() = default;

std::vector<std::vector<std::int16_t>>
VoiceActivityDetector::acceptSamples(std::span<const std::int16_t> samples)
{
    if (!m_impl || samples.empty()) {
        return {};
    }
    const float rms = computeRms(samples);
    m_impl->level.store(std::clamp(rms * 8.0f, 0.0f, 1.0f),
                        std::memory_order_relaxed);
    if (m_impl->silero) {
        return m_impl->acceptSilero(samples);
    }
    return m_impl->acceptEnergy(samples);
}

void VoiceActivityDetector::reset()
{
    if (m_impl) {
        m_impl->reset();
    }
}

bool VoiceActivityDetector::isSpeaking() const
{
    return m_impl && m_impl->speaking.load(std::memory_order_relaxed);
}

bool VoiceActivityDetector::usingSilero() const
{
    return m_impl && m_impl->silero != nullptr;
}

float VoiceActivityDetector::lastLevel() const
{
    return m_impl ? m_impl->level.load(std::memory_order_relaxed) : 0.0f;
}
} // namespace zenny::core
