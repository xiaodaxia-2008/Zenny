#include "scroll_stitcher.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <utility>

namespace zenny::core
{
namespace
{
float rowMeanDiff(const std::uint8_t *a, const std::uint8_t *b, int width,
                  int rowA, int rowB, int x0, int x1, int step)
{
    const std::size_t offsetA =
        static_cast<std::size_t>(rowA) * static_cast<std::size_t>(width) * 4;
    const std::size_t offsetB =
        static_cast<std::size_t>(rowB) * static_cast<std::size_t>(width) * 4;
    std::uint64_t sum = 0;
    std::uint64_t count = 0;
    for (int x = x0; x < x1; x += step) {
        const std::size_t pa = offsetA + static_cast<std::size_t>(x) * 4;
        const std::size_t pb = offsetB + static_cast<std::size_t>(x) * 4;
        sum += static_cast<std::uint64_t>(
            std::abs(static_cast<int>(a[pa]) - static_cast<int>(b[pb])));
        sum += static_cast<std::uint64_t>(std::abs(
            static_cast<int>(a[pa + 1]) - static_cast<int>(b[pb + 1])));
        sum += static_cast<std::uint64_t>(std::abs(
            static_cast<int>(a[pa + 2]) - static_cast<int>(b[pb + 2])));
        count += 3;
    }
    return count == 0 ? 0.0f
                      : static_cast<float>(sum) / static_cast<float>(count);
}

float rowHorizontalActivity(const std::uint8_t *buf, int width, int row, int x0,
                            int x1)
{
    if (x1 <= x0 + 2) {
        return 0.0f;
    }
    const std::size_t offset =
        static_cast<std::size_t>(row) * static_cast<std::size_t>(width) * 4;
    std::uint64_t sum = 0;
    std::uint64_t count = 0;
    for (int x = x0; x + 2 < x1; x += 2) {
        const std::size_t p0 = offset + static_cast<std::size_t>(x) * 4;
        const std::size_t p1 = offset + static_cast<std::size_t>(x + 2) * 4;
        sum += static_cast<std::uint64_t>(
            std::abs(static_cast<int>(buf[p0]) - static_cast<int>(buf[p1])));
        sum += static_cast<std::uint64_t>(std::abs(
            static_cast<int>(buf[p0 + 1]) - static_cast<int>(buf[p1 + 1])));
        sum += static_cast<std::uint64_t>(std::abs(
            static_cast<int>(buf[p0 + 2]) - static_cast<int>(buf[p1 + 2])));
        count += 3;
    }
    return count == 0 ? 0.0f
                      : static_cast<float>(sum) / static_cast<float>(count);
}

int detectStaticTop(const std::uint8_t *a, const std::uint8_t *b, int width,
                    int height, int maxRows, int x0, int x1)
{
    int top = 0;
    while (top < maxRows && top < height &&
           rowMeanDiff(a, b, width, top, top, x0, x1, 2) < 0.25f)
    {
        ++top;
    }
    return top;
}

int detectStaticBottom(const std::uint8_t *a, const std::uint8_t *b, int width,
                       int height, int maxRows, int x0, int x1)
{
    int bottom = 0;
    while (bottom < maxRows && bottom < height) {
        const int y = height - 1 - bottom;
        if (rowMeanDiff(a, b, width, y, y, x0, x1, 2) < 0.25f) {
            ++bottom;
        }
        else {
            break;
        }
    }
    return bottom;
}

struct RowStrip
{
    std::vector<std::uint8_t> pixels;
    int rowBytes = 0;
};

RowStrip extractRowStrip(const std::uint8_t *buf, int width, int activeTop,
                         int activeHeight, int x0, int x1, int xStep)
{
    RowStrip strip;
    const int cols = x1 > x0 ? (x1 - x0 + xStep - 1) / xStep : 0;
    strip.rowBytes = cols * 3;
    if (strip.rowBytes <= 0 || activeHeight <= 0) {
        return strip;
    }
    strip.pixels.reserve(static_cast<std::size_t>(activeHeight) *
                         static_cast<std::size_t>(strip.rowBytes));
    for (int row = 0; row < activeHeight; ++row) {
        const std::size_t rowOffset =
            static_cast<std::size_t>(activeTop + row) *
            static_cast<std::size_t>(width) * 4;
        for (int x = x0; x < x1; x += xStep) {
            const std::size_t p = rowOffset + static_cast<std::size_t>(x) * 4;
            strip.pixels.push_back(buf[p]);
            strip.pixels.push_back(buf[p + 1]);
            strip.pixels.push_back(buf[p + 2]);
        }
    }
    return strip;
}

float stripOverlapScore(const RowStrip &prev, const RowStrip &curr, int dy,
                        int overlap, int sampleRows)
{
    if (overlap <= 0 || prev.rowBytes <= 0 || curr.rowBytes <= 0 || dy < 0 ||
        dy >= std::numeric_limits<int>::max() / 2)
    {
        return std::numeric_limits<float>::max();
    }
    const int stride = std::max(1, overlap / sampleRows);
    std::uint64_t sum = 0;
    std::uint64_t rowsChecked = 0;
    for (int r = 0; r < overlap; r += stride) {
        const std::size_t aOff = static_cast<std::size_t>(dy + r) *
                                 static_cast<std::size_t>(prev.rowBytes);
        const std::size_t bOff = static_cast<std::size_t>(r) *
                                 static_cast<std::size_t>(curr.rowBytes);
        if (aOff + static_cast<std::size_t>(prev.rowBytes) >
                prev.pixels.size() ||
            bOff + static_cast<std::size_t>(curr.rowBytes) > curr.pixels.size())
        {
            continue;
        }
        std::uint64_t rowSum = 0;
        for (int i = 0; i < prev.rowBytes; ++i) {
            rowSum += static_cast<std::uint64_t>(
                std::abs(static_cast<int>(prev.pixels[aOff + i]) -
                         static_cast<int>(curr.pixels[bOff + i])));
        }
        sum += rowSum;
        ++rowsChecked;
    }
    if (rowsChecked == 0) {
        return std::numeric_limits<float>::max();
    }
    return static_cast<float>(sum) /
           static_cast<float>(rowsChecked *
                              static_cast<std::uint64_t>(prev.rowBytes));
}

float overlapScore(const std::uint8_t *prev, const std::uint8_t *curr,
                   int width, int activeTop, int dy, int overlap, int x0,
                   int x1, int xStep, int sampleRows)
{
    if (overlap <= 0) {
        return std::numeric_limits<float>::max();
    }
    const int stride = std::max(1, overlap / sampleRows);
    float sum = 0.0f;
    int count = 0;
    for (int r = 0; r < overlap; r += stride) {
        sum += rowMeanDiff(prev, curr, width, activeTop + dy + r, activeTop + r,
                           x0, x1, xStep);
        ++count;
    }
    return count == 0 ? std::numeric_limits<float>::max()
                      : sum / static_cast<float>(count);
}

bool findBestVerticalOffset(const std::uint8_t *prev, const std::uint8_t *curr,
                            int width, int activeTop, int activeBottom, int x0,
                            int x1, int maxDy, int &bestDy)
{
    const int activeH = activeBottom - activeTop;
    if (activeH <= 12 || maxDy <= 0) {
        return false;
    }
    const int stripXStep = std::max(3, (x1 - x0 + 95) / 96);
    const RowStrip prevStrip =
        extractRowStrip(prev, width, activeTop, activeH, x0, x1, stripXStep);
    const RowStrip currStrip =
        extractRowStrip(curr, width, activeTop, activeH, x0, x1, stripXStep);
    if (prevStrip.rowBytes == 0 || currStrip.rowBytes == 0) {
        return false;
    }
    const float zeroShiftScore =
        stripOverlapScore(prevStrip, currStrip, 0, activeH, 48);
    if (zeroShiftScore < 0.12f) {
        return false;
    }
    int best = 0;
    float bestScore = std::numeric_limits<float>::max();
    float runnerUp = std::numeric_limits<float>::max();
    for (int dy = 1; dy <= maxDy; ++dy) {
        const float error =
            stripOverlapScore(prevStrip, currStrip, dy, activeH - dy, 40);
        if (error < bestScore) {
            runnerUp = bestScore;
            bestScore = error;
            best = dy;
        }
        else {
            runnerUp = std::min(runnerUp, error);
        }
    }
    if (runnerUp - bestScore < std::max(bestScore * 0.15f, 0.04f)) {
        return false;
    }
    const auto score = [&](int dy, int xStep, int rows) {
        return overlapScore(prev, curr, width, activeTop, dy, activeH - dy, x0,
                            x1, xStep, rows);
    };
    const int verifyRows = std::min(activeH, 180);
    const float verifiedScore = score(best, 2, verifyRows);
    const float verifiedZero = score(0, 2, verifyRows);
    if (verifiedScore < 8.0f && verifiedScore * 1.45f + 0.08f < verifiedZero) {
        bestDy = best;
        return true;
    }
    const int overlap = activeH - best;
    const int coreOverlap = overlap * 3 / 4;
    if (coreOverlap >= 24) {
        const int coreRows = std::min(coreOverlap, 160);
        const float coreScore = overlapScore(prev, curr, width, activeTop, best,
                                             coreOverlap, x0, x1, 2, coreRows);
        const float coreZero = overlapScore(prev, curr, width, activeTop, 0,
                                            coreOverlap, x0, x1, 2, coreRows);
        if (coreScore < 1.5f && coreScore * 1.45f + 0.08f < coreZero) {
            bestDy = best;
            return true;
        }
    }
    return false;
}

int chooseBestSeam(const std::uint8_t *prev, const std::uint8_t *curr,
                   int width, int activeTop, int overlapEnd, int dy, int x0,
                   int x1)
{
    const int overlapH = overlapEnd - activeTop;
    if (overlapH <= 4) {
        return activeTop + overlapH / 2;
    }
    const int bottomMargin = std::min(overlapH / 3, 24);
    const int topMargin = std::min(overlapH / 4, 12);
    const int hi = std::max(activeTop, overlapEnd - bottomMargin);
    const int lo = std::max(std::min(activeTop + topMargin, hi),
                            std::max(activeTop, hi - 120));
    const int lastValid = overlapEnd - 1;
    int bestY = hi;
    float bestCost = std::numeric_limits<float>::max();
    for (int y = lo; y <= hi; ++y) {
        const int yPrev = std::max(activeTop, y - 1);
        const int yNext = std::min(lastValid, y + 1);
        const float d0 =
            rowMeanDiff(prev, curr, width, yPrev + dy, yPrev, x0, x1, 2);
        const float d1 = rowMeanDiff(prev, curr, width, y + dy, y, x0, x1, 2);
        const float d2 =
            rowMeanDiff(prev, curr, width, yNext + dy, yNext, x0, x1, 2);
        const float localDiff = (d0 + d1 * 2.0f + d2) * 0.25f;
        const float activity = rowHorizontalActivity(curr, width, y, x0, x1);
        const float cost = localDiff * 8.0f + activity * 0.25f;
        if (cost < bestCost) {
            bestCost = cost;
            bestY = y;
        }
    }
    return bestY;
}
} // namespace

bool ScrollStitcher::start(const CapturedImage &firstFrame)
{
    if (firstFrame.empty() || firstFrame.stride < firstFrame.width * 4 ||
        firstFrame.pixels.size() <
            static_cast<std::size_t>(firstFrame.stride) * firstFrame.height)
    {
        return false;
    }
    width = firstFrame.width;
    height = firstFrame.height;
    if (width < 16 || height < 16) {
        width = 0;
        height = 0;
        return false;
    }
    body.resize(static_cast<std::size_t>(height) * rowBytes());
    for (int y = 0; y < height; ++y) {
        const auto *src = firstFrame.pixels.data() +
                          static_cast<std::size_t>(y) * firstFrame.stride;
        std::copy_n(src, rowBytes(),
                    body.data() + static_cast<std::size_t>(y) * rowBytes());
    }
    lastFrame = body;
    footer.clear();
    bodyHeight = height;
    footerHeight = 0;
    frames = 1;
    return true;
}

StitchUpdate ScrollStitcher::addFrame(const CapturedImage &frame)
{
    if (!started()) {
        return StitchUpdate::SizeMismatch;
    }
    if (frame.width != width || frame.height != height ||
        frame.stride < width * 4 ||
        frame.pixels.size() <
            static_cast<std::size_t>(frame.stride) * frame.height)
    {
        return StitchUpdate::SizeMismatch;
    }
    return addCanonicalFrame(frame);
}

StitchUpdate ScrollStitcher::addCanonicalFrame(const CapturedImage &frame)
{
    const int w = width;
    const int h = height;
    const std::size_t bytesPerRow = rowBytes();
    std::vector<std::uint8_t> curr(static_cast<std::size_t>(h) * bytesPerRow);
    for (int y = 0; y < h; ++y) {
        const auto *src =
            frame.pixels.data() + static_cast<std::size_t>(y) * frame.stride;
        std::copy_n(src, bytesPerRow,
                    curr.data() + static_cast<std::size_t>(y) * bytesPerRow);
    }
    if (curr == lastFrame) {
        return StitchUpdate::Unchanged;
    }
    const int xStart = std::min(w / 20, 12);
    const int xEnd = w > 80 ? w - 22 : w;
    const int maxStatic = h / 3;
    const int staticTop = detectStaticTop(lastFrame.data(), curr.data(), w, h,
                                          maxStatic, xStart, xEnd);
    const int staticBottom = detectStaticBottom(lastFrame.data(), curr.data(),
                                                w, h, maxStatic, xStart, xEnd);
    const int activeTop = staticTop;
    const int activeBottom = h - staticBottom;
    if (activeBottom <= activeTop + 12) {
        return StitchUpdate::Unchanged;
    }
    const int activeH = activeBottom - activeTop;
    const int maxDy = std::min(activeH * 85 / 100, activeH - 12);
    int dy = 0;
    if (!findBestVerticalOffset(lastFrame.data(), curr.data(), w, activeTop,
                                activeBottom, xStart, xEnd, maxDy, dy))
    {
        return StitchUpdate::Unchanged;
    }
    const int prevBodyEnd = h - footerHeight;
    const int overlapEnd = std::min(activeBottom, prevBodyEnd) - dy;
    if (overlapEnd <= activeTop) {
        return StitchUpdate::NoOverlap;
    }
    const int seam = chooseBestSeam(lastFrame.data(), curr.data(), w, activeTop,
                                    overlapEnd, dy, xStart, xEnd);
    const int prevFrameStart = bodyHeight + footerHeight - h;
    const std::size_t keepRows =
        static_cast<std::size_t>(std::max(0, prevFrameStart + seam + dy));
    body.resize(std::min(body.size(), keepRows * bytesPerRow));
    if (activeBottom > seam) {
        const std::size_t appendOffset =
            static_cast<std::size_t>(seam) * bytesPerRow;
        const std::size_t appendEnd =
            static_cast<std::size_t>(activeBottom) * bytesPerRow;
        body.insert(body.end(), curr.begin() + appendOffset,
                    curr.begin() + appendEnd);
    }
    bodyHeight = static_cast<int>(keepRows) + std::max(0, activeBottom - seam);
    footerHeight = staticBottom;
    footer.assign(curr.begin() +
                      static_cast<std::size_t>(activeBottom) * bytesPerRow,
                  curr.end());
    lastFrame = std::move(curr);
    ++frames;
    return StitchUpdate::Appended;
}

CapturedImage ScrollStitcher::snapshot() const
{
    CapturedImage result;
    if (!started()) {
        return result;
    }
    result.width = width;
    result.height = bodyHeight + footerHeight;
    result.stride = width * 4;
    result.pixels.reserve(static_cast<std::size_t>(result.height) *
                          static_cast<std::size_t>(result.stride));
    const std::size_t bodyBytes = std::min(
        body.size(), static_cast<std::size_t>(bodyHeight) * rowBytes());
    result.pixels.insert(result.pixels.end(), body.begin(),
                         body.begin() + static_cast<std::ptrdiff_t>(bodyBytes));
    const std::size_t footerBytes = std::min(
        footer.size(), static_cast<std::size_t>(footerHeight) * rowBytes());
    result.pixels.insert(result.pixels.end(), footer.begin(),
                         footer.begin() +
                             static_cast<std::ptrdiff_t>(footerBytes));
    return result;
}
} // namespace zenny::core
