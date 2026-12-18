#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace zenny::core
{
struct OverlayKeyLabel
{
    std::string text;
    float opacity = 1.0f;
};

struct FrameOverlayOptions
{
    bool mouseHighlight = false;
    bool keyboardDisplay = false;
    bool cursorValid = false;
    float cursorX = 0.0f;
    float cursorY = 0.0f;
    float clickPulse = 0.0f;
    std::vector<OverlayKeyLabel> keys;
};

// Draws recording overlays (mouse spotlight and recent key presses) directly
// into a BGRA frame buffer.
void drawFrameOverlay(std::uint8_t *pixels, int width, int height, int stride,
                      const FrameOverlayOptions &options);
} // namespace zenny::core
