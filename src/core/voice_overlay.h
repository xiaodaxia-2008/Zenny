#pragma once

#include <memory>
#include <string>

namespace zenny::core
{
// Lightweight native status overlay shown while recording, recognizing or
// revising text. Implementations are platform specific and must not depend on
// any UI toolkit.
struct OverlayContent
{
    std::string title;
    std::string detail;
    // Draws the activity indicator and keeps it blinking.
    bool busy = false;
    double opacity = 0.85;
};

class VoiceOverlay
{
public:
    virtual ~VoiceOverlay() = default;
    virtual void show(const OverlayContent &content) = 0;
    // Closes the overlay after the delay, replacing any pending timer.
    virtual void hideAfter(int milliseconds) = 0;
    virtual void hide() = 0;
};

// Returns nullptr on platforms without a native overlay implementation.
std::unique_ptr<VoiceOverlay> createVoiceOverlay();
} // namespace zenny::core
