#include "recording_options.h"

namespace zenny::core
{
RecordingPreset recordingPresetFor(RecordingQuality quality)
{
    switch (quality) {
    case RecordingQuality::Original:
        return RecordingPreset{0, 30, 0};
    case RecordingQuality::High:
        return RecordingPreset{1920, 24, 4000};
    case RecordingQuality::Low:
        return RecordingPreset{854, 10, 1000};
    case RecordingQuality::Medium:
    default:
        return RecordingPreset{1280, 15, 2000};
    }
}

const char *recordingQualityKey(RecordingQuality quality)
{
    switch (quality) {
    case RecordingQuality::Original:
        return "original";
    case RecordingQuality::High:
        return "high";
    case RecordingQuality::Low:
        return "low";
    case RecordingQuality::Medium:
    default:
        return "medium";
    }
}

RecordingQuality recordingQualityFromKey(std::string_view key)
{
    if (key == "original") {
        return RecordingQuality::Original;
    }
    if (key == "high") {
        return RecordingQuality::High;
    }
    if (key == "low") {
        return RecordingQuality::Low;
    }
    return RecordingQuality::Medium;
}

const char *recordingCodecKey(RecordingCodec codec)
{
    return codec == RecordingCodec::H265 ? "h265" : "h264";
}

RecordingCodec recordingCodecFromKey(std::string_view key)
{
    return key == "h265" ? RecordingCodec::H265 : RecordingCodec::H264;
}

const char *recordingAudioSourceKey(RecordingAudioSource source)
{
    switch (source) {
    case RecordingAudioSource::System:
        return "system";
    case RecordingAudioSource::Microphone:
        return "microphone";
    case RecordingAudioSource::SystemAndMicrophone:
        return "mixed";
    case RecordingAudioSource::None:
    default:
        return "none";
    }
}

RecordingAudioSource recordingAudioSourceFromKey(std::string_view key)
{
    if (key == "system") {
        return RecordingAudioSource::System;
    }
    if (key == "microphone") {
        return RecordingAudioSource::Microphone;
    }
    if (key == "mixed") {
        return RecordingAudioSource::SystemAndMicrophone;
    }
    return RecordingAudioSource::None;
}
} // namespace zenny::core
