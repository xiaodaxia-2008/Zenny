#pragma once

#include "../core/video_editor.h"

#include <memory>
#include <vector>

namespace zenny::gui
{
// Plays the source audio of the video being previewed, skipping deleted clip
// ranges. The decoding is done once when the video is loaded; playback streams
// from the decoded PCM buffer through miniaudio.
class AudioPreview final
{
public:
    AudioPreview();
    ~AudioPreview();

    AudioPreview(const AudioPreview &) = delete;
    AudioPreview &operator=(const AudioPreview &) = delete;

    void setAudio(core::AudioPcm pcm);
    bool hasAudio() const;
    void start(double fromMs, const std::vector<core::VideoSegment> &segments);
    void stop();
    bool playing() const;
    bool finished() const;
    double positionMs() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace zenny::gui
