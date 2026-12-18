#pragma once

#include <cstdint>
#include <string>

namespace zenny::core
{
// Draws a centered bottom subtitle with an outline onto an RGBA8888 frame.
// Implementations live in src/core/<platform>/subtitle_rasterizer.cpp.
bool drawSubtitleOverlay(std::uint8_t *rgba, int width, int height,
                         const std::string &text);
} // namespace zenny::core
