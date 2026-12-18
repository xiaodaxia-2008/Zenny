#pragma once

#include "screenshot.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace zenny::core
{
enum class StitchUpdate
{
    Unchanged,
    Appended,
    NoOverlap,
    SizeMismatch,
};

// Stitches vertically scrolling screen captures of one fixed region into a
// single tall image. Headers and footers that stay still while the content
// scrolls are detected and kept once.
class ScrollStitcher final
{
public:
    ScrollStitcher() = default;

    bool start(const CapturedImage &firstFrame);
    StitchUpdate addFrame(const CapturedImage &frame);

    // Flattened current result (body + fixed footer), valid until the next
    // addFrame or start.
    CapturedImage snapshot() const;

    int frameWidth() const
    {
        return width;
    }

    int frameHeight() const
    {
        return height;
    }

    int stitchedFrames() const
    {
        return frames;
    }

    int totalHeight() const
    {
        return bodyHeight + footerHeight;
    }

    bool started() const
    {
        return width > 0 && height > 0;
    }

private:
    StitchUpdate addCanonicalFrame(const CapturedImage &frame);

    std::size_t rowBytes() const
    {
        return static_cast<std::size_t>(width) * 4;
    }

    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> body;
    std::vector<std::uint8_t> footer;
    std::vector<std::uint8_t> lastFrame;
    int bodyHeight = 0;
    int footerHeight = 0;
    int frames = 0;
};
} // namespace zenny::core
