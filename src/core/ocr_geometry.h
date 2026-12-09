#pragma once

#include <array>
#include <span>
#include <vector>

namespace zenny::core
{
struct OcrPoint
{
    float x = 0;
    float y = 0;
};

struct OcrDetection
{
    std::array<OcrPoint, 4> quad{};
    float score = 0;
};

// Find and expand text regions in the detector probability map.
std::vector<OcrDetection> detectOcrRegions(std::span<const float> probability,
                                           int width, int height);
} // namespace zenny::core
