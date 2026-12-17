#include "screenshot.h"

#include <algorithm>
#include <cstring>
#include <leptonica/allheaders.h>
#include <memory>

namespace zenny::core
{
namespace
{
struct PixDeleter
{
    void operator()(PIX *pix) const
    {
        if (pix) {
            pixDestroy(&pix);
        }
    }
};

using Pix = std::unique_ptr<PIX, PixDeleter>;
} // namespace

CapturedImage cropImage(const CapturedImage &source, int x, int y, int width,
                        int height)
{
    CapturedImage result;
    if (source.empty() || width <= 0 || height <= 0) {
        return result;
    }
    const int left = std::clamp(x, 0, source.width);
    const int top = std::clamp(y, 0, source.height);
    const int right = std::clamp(x + width, left, source.width);
    const int bottom = std::clamp(y + height, top, source.height);
    const int cropWidth = right - left;
    const int cropHeight = bottom - top;
    if (cropWidth <= 0 || cropHeight <= 0) {
        return result;
    }
    result.width = cropWidth;
    result.height = cropHeight;
    result.stride = cropWidth * 4;
    result.pixels.resize(static_cast<std::size_t>(result.stride) * cropHeight);
    for (int row = 0; row < cropHeight; ++row) {
        const auto *src = source.pixels.data() +
                          static_cast<std::size_t>(top + row) * source.stride +
                          static_cast<std::size_t>(left) * 4;
        auto *dst = result.pixels.data() +
                    static_cast<std::size_t>(row) * result.stride;
        std::memcpy(dst, src, static_cast<std::size_t>(result.stride));
    }
    return result;
}

std::expected<std::vector<std::uint8_t>, std::string>
encodePng(const CapturedImage &image)
{
    if (image.empty() || image.stride < image.width * 4 ||
        image.pixels.size() <
            static_cast<std::size_t>(image.stride) * image.height)
    {
        return std::unexpected("invalid image buffer");
    }
    Pix pix(pixCreateNoInit(image.width, image.height, 32));
    if (!pix) {
        return std::unexpected("cannot allocate PNG image");
    }
    auto *dst = pixGetData(pix.get());
    const int wordsPerLine = pixGetWpl(pix.get());
    for (int y = 0; y < image.height; ++y) {
        const auto *row =
            image.pixels.data() + static_cast<std::size_t>(y) * image.stride;
        auto *out = dst + static_cast<std::size_t>(y) * wordsPerLine;
        for (int x = 0; x < image.width; ++x) {
            const auto *pixel = row + static_cast<std::size_t>(x) * 4;
            out[x] = (static_cast<l_uint32>(pixel[2]) << 24) |
                     (static_cast<l_uint32>(pixel[1]) << 16) |
                     (static_cast<l_uint32>(pixel[0]) << 8);
        }
    }
    l_uint8 *encoded = nullptr;
    std::size_t encodedSize = 0;
    if (pixWriteMemPng(&encoded, &encodedSize, pix.get(), 0.0f) != 0 ||
        !encoded)
    {
        if (encoded) {
            lept_free(encoded);
        }
        return std::unexpected("PNG encoding failed");
    }
    std::vector<std::uint8_t> result(encoded, encoded + encodedSize);
    lept_free(encoded);
    return result;
}

std::string base64Encode(const std::uint8_t *data, std::size_t size)
{
    static constexpr char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (!data || size == 0) {
        return {};
    }
    std::string result;
    result.reserve(((size + 2) / 3) * 4);
    std::size_t index = 0;
    while (index + 3 <= size) {
        const std::uint32_t value =
            (static_cast<std::uint32_t>(data[index]) << 16) |
            (static_cast<std::uint32_t>(data[index + 1]) << 8) |
            static_cast<std::uint32_t>(data[index + 2]);
        result.push_back(kTable[(value >> 18) & 63]);
        result.push_back(kTable[(value >> 12) & 63]);
        result.push_back(kTable[(value >> 6) & 63]);
        result.push_back(kTable[value & 63]);
        index += 3;
    }
    const std::size_t remaining = size - index;
    if (remaining == 1) {
        const std::uint32_t value = static_cast<std::uint32_t>(data[index])
                                    << 16;
        result.push_back(kTable[(value >> 18) & 63]);
        result.push_back(kTable[(value >> 12) & 63]);
        result.push_back('=');
        result.push_back('=');
    }
    else if (remaining == 2) {
        const std::uint32_t value =
            (static_cast<std::uint32_t>(data[index]) << 16) |
            (static_cast<std::uint32_t>(data[index + 1]) << 8);
        result.push_back(kTable[(value >> 18) & 63]);
        result.push_back(kTable[(value >> 12) & 63]);
        result.push_back(kTable[(value >> 6) & 63]);
        result.push_back('=');
    }
    return result;
}
} // namespace zenny::core
