#include "recording_overlay.h"
#include "screenshot.h"

namespace zenny::core
{
// Platforms without a native overlay return nullptr; hosts that need one
// (such as the GUI) provide their own implementation through ServiceOptions.
std::unique_ptr<ScreenshotOverlay> createScreenshotOverlay()
{
    return {};
}

std::unique_ptr<RecordingOverlay> createRecordingOverlay()
{
    return {};
}
} // namespace zenny::core
