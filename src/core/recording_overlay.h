#pragma once

#include <functional>
#include <memory>

namespace zenny::core
{
// Shows a click-through recording border around the region and a small
// control bar with elapsed time and a Stop button.
class RecordingOverlay
{
public:
    virtual ~RecordingOverlay() = default;
    virtual void show(int x, int y, int width, int height, bool chinese,
                      std::function<void()> onStop) = 0;
    virtual void hide() = 0;
};

// Returns nullptr on platforms without a native recording overlay.
std::unique_ptr<RecordingOverlay> createRecordingOverlay();
} // namespace zenny::core
