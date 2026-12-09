#include "../src/core/ocr_geometry.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

int main()
{
    constexpr int width = 240, height = 160;
    const auto require = [](bool value) {
        if (!value) {
            throw std::runtime_error("OCR geometry regression");
        }
    };
    std::vector<float> map(width * height, 0.0F);
    require(zenny::core::detectOcrRegions(map, width, height).empty());

    // A tilted text region, plus a separate region below the confidence limit.
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const float dx = x - 100.0F, dy = y - 60.0F;
            const float u = dx * 0.94F + dy * 0.342F;
            const float v = -dx * 0.342F + dy * 0.94F;
            if (std::abs(u) < 45 && std::abs(v) < 10) {
                map[y * width + x] = 0.9F;
            }
            if (x >= 160 && x < 210 && y >= 115 && y < 135) {
                map[y * width + x] = 0.4F;
            }
        }
    }
    const auto regions = zenny::core::detectOcrRegions(map, width, height);
    require(regions.size() == 1);
    require(regions.front().score > 0.8F);
    float minX = width, maxX = 0, minY = height, maxY = 0;
    for (const auto &point : regions.front().quad) {
        require(std::isfinite(point.x) && std::isfinite(point.y));
        minX = std::min(minX, point.x);
        maxX = std::max(maxX, point.x);
        minY = std::min(minY, point.y);
        maxY = std::max(maxY, point.y);
    }
    require(minX < 60 && maxX > 140 && minY < 40 && maxY > 80);
}
