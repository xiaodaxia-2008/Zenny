#include "ocr_geometry.h"

#include <algorithm>
#include <array>
#include <clipper2/clipper.h>
#include <cmath>
#include <leptonica/allheaders.h>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>

namespace zenny::core
{
namespace
{
using Point = Clipper2Lib::PointD;
using Path = Clipper2Lib::PathD;

struct PixDeleter
{
    void operator()(PIX *p) const
    {
        pixDestroy(&p);
    }
};

struct PtaDeleter
{
    void operator()(PTA *p) const
    {
        ptaDestroy(&p);
    }
};

struct PtaaDeleter
{
    void operator()(PTAA *p) const
    {
        ptaaDestroy(&p);
    }
};

using Pix = std::unique_ptr<PIX, PixDeleter>;
using Pta = std::unique_ptr<PTA, PtaDeleter>;
using Ptaa = std::unique_ptr<PTAA, PtaaDeleter>;

double cross(const Point &a, const Point &b, const Point &c)
{
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

Path convexHull(Path points)
{
    std::sort(points.begin(), points.end(), [](const Point &a, const Point &b) {
        return a.x == b.x ? a.y < b.y : a.x < b.x;
    });
    points.erase(std::unique(points.begin(), points.end(),
                             [](const Point &a, const Point &b) {
                                 return a.x == b.x && a.y == b.y;
                             }),
                 points.end());
    if (points.size() < 3) {
        return {};
    }
    Path hull(points.size() * 2);
    size_t count = 0;
    for (const auto &p : points) {
        while (count >= 2 && cross(hull[count - 2], hull[count - 1], p) <= 0) {
            --count;
        }
        hull[count++] = p;
    }
    const size_t lower = count;
    for (size_t i = points.size() - 1; i-- > 0;) {
        const auto &p = points[i];
        while (count > lower && cross(hull[count - 2], hull[count - 1], p) <= 0)
        {
            --count;
        }
        hull[count++] = p;
    }
    hull.resize(count - 1);
    return hull;
}

struct Rect
{
    std::array<OcrPoint, 4> corners{};
    double minSide = 0;
};

std::optional<Rect> minimumRect(const Path &points)
{
    const auto hull = convexHull(points);
    if (hull.size() < 3) {
        return std::nullopt;
    }
    double bestArea = std::numeric_limits<double>::infinity();
    Rect best;
    for (size_t i = 0; i < hull.size(); ++i) {
        const Point &a = hull[i], &b = hull[(i + 1) % hull.size()];
        const double dx = b.x - a.x, dy = b.y - a.y;
        const double length = std::hypot(dx, dy);
        if (length == 0) {
            continue;
        }
        const double ux = dx / length, uy = dy / length;
        double minU = std::numeric_limits<double>::infinity(), maxU = -minU;
        double minV = minU, maxV = -minU;
        for (const auto &p : hull) {
            const double u = p.x * ux + p.y * uy;
            const double v = -p.x * uy + p.y * ux;
            minU = std::min(minU, u);
            maxU = std::max(maxU, u);
            minV = std::min(minV, v);
            maxV = std::max(maxV, v);
        }
        const double area = (maxU - minU) * (maxV - minV);
        if (area >= bestArea) {
            continue;
        }
        bestArea = area;
        best.minSide = std::min(maxU - minU, maxV - minV);
        const std::array<std::pair<double, double>, 4> coords = {
            {{minU, minV}, {maxU, minV}, {maxU, maxV}, {minU, maxV}}};
        for (size_t j = 0; j < coords.size(); ++j) {
            const auto [u, v] = coords[j];
            best.corners[j] = {static_cast<float>(u * ux - v * uy),
                               static_cast<float>(u * uy + v * ux)};
        }
    }
    if (!std::isfinite(bestArea)) {
        return std::nullopt;
    }
    auto corners = best.corners;
    const auto sum = [](const OcrPoint &p) { return p.x + p.y; };
    const auto diff = [](const OcrPoint &p) { return p.x - p.y; };
    const auto bySum = [&](const OcrPoint &a, const OcrPoint &b) {
        return sum(a) < sum(b);
    };
    const auto byDiff = [&](const OcrPoint &a, const OcrPoint &b) {
        return diff(a) < diff(b);
    };
    best.corners = {*std::min_element(corners.begin(), corners.end(), bySum),
                    *std::max_element(corners.begin(), corners.end(), byDiff),
                    *std::max_element(corners.begin(), corners.end(), bySum),
                    *std::min_element(corners.begin(), corners.end(), byDiff)};
    return best;
}

double area(const Path &path)
{
    double sum = 0;
    for (size_t i = 0; i < path.size(); ++i) {
        const auto &a = path[i], &b = path[(i + 1) % path.size()];
        sum += a.x * b.y - b.x * a.y;
    }
    return std::abs(sum) * 0.5;
}

float meanProbability(PTA *contour, std::span<const float> probability,
                      int width, int height)
{
    int xmin = 0, ymin = 0;
    Pix border(pixRenderPolygon(contour, 1, &xmin, &ymin));
    if (!border) {
        return 0;
    }
    Pix mask(pixFillPolygon(border.get(), contour, xmin, ymin));
    if (!mask) {
        return 0;
    }
    double sum = 0;
    size_t count = 0;
    const int maxY = std::min(height, pixGetHeight(mask.get()));
    const int maxX = std::min(width, pixGetWidth(mask.get()));
    for (int y = std::max(0, ymin); y < maxY; ++y) {
        for (int x = std::max(0, xmin); x < maxX; ++x) {
            l_uint32 pixel = 0;
            pixGetPixel(mask.get(), x, y, &pixel);
            if (pixel) {
                sum += probability[static_cast<size_t>(y) * width + x];
                ++count;
            }
        }
    }
    return count ? static_cast<float>(sum / count) : 0;
}
} // namespace

std::vector<OcrDetection> detectOcrRegions(std::span<const float> probability,
                                           int width, int height)
{
    if (width <= 0 || height <= 0 ||
        probability.size() != static_cast<size_t>(width) * height)
    {
        throw std::runtime_error("invalid OCR probability map");
    }
    Pix bitmap(pixCreate(width, height, 1));
    if (!bitmap) {
        throw std::runtime_error("failed to allocate OCR bitmap");
    }
    bool any = false;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            if (probability[static_cast<size_t>(y) * width + x] > 0.3F) {
                pixSetPixel(bitmap.get(), x, y, 1);
                any = true;
            }
        }
    }
    if (!any) {
        return {};
    }
    Ptaa borders(pixGetOuterBordersPtaa(bitmap.get()));
    if (!borders) {
        throw std::runtime_error("failed to find OCR contours");
    }
    std::vector<OcrDetection> output;
    for (int i = 0; i < ptaaGetCount(borders.get()); ++i) {
        Pta contour(ptaaGetPta(borders.get(), i, L_CLONE));
        Path path;
        const int n = ptaGetCount(contour.get());
        path.reserve(n);
        for (int j = 0; j < n; ++j) {
            l_float32 x = 0, y = 0;
            ptaGetPt(contour.get(), j, &x, &y);
            if (path.empty() || path.back().x != x || path.back().y != y) {
                path.emplace_back(x, y);
            }
        }
        if (path.size() > 1 && path.front() == path.back()) {
            path.pop_back();
        }
        if (path.size() < 3 || area(path) < 100.0) {
            continue;
        }
        const auto original = minimumRect(path);
        if (!original || original->minSide < 3.0) {
            continue;
        }
        const float score =
            meanProbability(contour.get(), probability, width, height);
        if (score < 0.6F) {
            continue;
        }
        double perimeter = 0;
        for (size_t j = 0; j < path.size(); ++j) {
            const auto &a = path[j], &b = path[(j + 1) % path.size()];
            perimeter += std::hypot(a.x - b.x, a.y - b.y);
        }
        if (perimeter <= 0) {
            continue;
        }
        const auto expanded = Clipper2Lib::InflatePaths(
            {path}, 1.4 * area(path) / perimeter, Clipper2Lib::JoinType::Round,
            Clipper2Lib::EndType::Polygon);
        if (expanded.empty()) {
            continue;
        }
        const auto largest = std::max_element(
            expanded.begin(), expanded.end(),
            [](const Path &a, const Path &b) { return area(a) < area(b); });
        const auto rect = minimumRect(*largest);
        if (rect) {
            output.push_back({rect->corners, score});
        }
    }
    return output;
}
} // namespace zenny::core
