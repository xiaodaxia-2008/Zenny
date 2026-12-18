#pragma once

#include "../core/recording_overlay.h"
#include "../core/screenshot.h"
#include "../core/voice_overlay.h"

#include <memory>

namespace zenny::gui
{
// Cross-platform overlays painted with Raven. They must be created and used
// while the Raven event loop is running in this process: calls from worker
// threads are marshalled to the Raven UI thread with Rtask_post.
std::unique_ptr<core::ScreenshotOverlay> createRavenScreenshotOverlay();
std::unique_ptr<core::RecordingOverlay> createRavenRecordingOverlay();
std::unique_ptr<core::VoiceOverlay> createRavenVoiceOverlay();
} // namespace zenny::gui
