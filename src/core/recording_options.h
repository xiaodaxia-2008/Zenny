#pragma once

#include "video_encoder.h"

#include <string_view>

namespace zenny::core
{
enum class RecordingQuality
{
    Original,
    High,
    Medium,
    Low,
};

enum class RecordingAudioSource
{
    None,
    System,
    Microphone,
    SystemAndMicrophone,
};

struct RecordingPreset
{
    int maxLongEdge = 1280;
    int fps = 15;
    int bitrateKbps = 2000;
};

struct ScreenRecordingOptions
{
    RecordingQuality quality = RecordingQuality::Medium;
    RecordingCodec codec = RecordingCodec::H264;
    RecordingAudioSource audioSource = RecordingAudioSource::None;
    bool mouseHighlight = false;
    bool keyboardDisplay = false;
};

RecordingPreset recordingPresetFor(RecordingQuality quality);
const char *recordingQualityKey(RecordingQuality quality);
RecordingQuality recordingQualityFromKey(std::string_view key);
const char *recordingCodecKey(RecordingCodec codec);
RecordingCodec recordingCodecFromKey(std::string_view key);
const char *recordingAudioSourceKey(RecordingAudioSource source);
RecordingAudioSource recordingAudioSourceFromKey(std::string_view key);
} // namespace zenny::core
