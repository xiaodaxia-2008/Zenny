#pragma once

#include "recording_options.h"
#include "video_encoder.h"

#include <functional>
#include <memory>

namespace zenny::core
{
enum class RecordingOverlayState
{
    Preparing,
    Recording,
    Paused,
    Finishing,
};

struct RecordingOverlayCallbacks
{
    std::function<void()> onStart;
    std::function<void()> onPause;
    std::function<void()> onResume;
    std::function<void()> onStop;
    std::function<void()> onCancel;
    std::function<void(const ScreenRecordingOptions &)> onOptionsChanged;
};

// Shows a click-through recording border around the region and a floating
// toolbar with start/pause/stop, quality, codec, audio source and tracking
// switches.
class RecordingOverlay
{
public:
    virtual ~RecordingOverlay() = default;
    virtual void show(int x, int y, int width, int height, bool chinese,
                      RecordingFormat format,
                      const ScreenRecordingOptions &options,
                      RecordingOverlayCallbacks callbacks) = 0;
    virtual void setState(RecordingOverlayState state) = 0;
    virtual void hide() = 0;
};

// Returns nullptr on platforms without a native recording overlay.
std::unique_ptr<RecordingOverlay> createRecordingOverlay();
} // namespace zenny::core
