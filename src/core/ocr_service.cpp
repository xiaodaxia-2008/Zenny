#include "ocr_service.h"
#include "ocr_geometry.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <leptonica/allheaders.h>
#include <onnxruntime_cxx_api.h>
#include <optional>
#include <stdexcept>
#include <vector>

namespace zenny::core
{
namespace
{
struct TextBox
{
    std::array<OcrPoint, 4> quad{};
    float detectionScore = 0.0F;
    float recognitionScore = 0.0F;
    std::string text;
};

struct RecognitionInput
{
    std::vector<float> values;
    int width = 0;
};

struct RecognitionResult
{
    std::string text;
    float score = 0.0F;
};

struct AngleResult
{
    bool rotate180 = false;
};

Ort::SessionOptions sessionOptions()
{
    Ort::SessionOptions options;
    options.SetIntraOpNumThreads(4);
    options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    return options;
}

Ort::Value runModel(Ort::Session &session, const std::vector<float> &input,
                    const std::vector<int64_t> &shape)
{
    Ort::AllocatorWithDefaultOptions allocator;
    auto inputName = session.GetInputNameAllocated(0, allocator);
    auto outputName = session.GetOutputNameAllocated(0, allocator);
    const char *inputNames[] = {inputName.get()};
    const char *outputNames[] = {outputName.get()};
    Ort::MemoryInfo memory =
        Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    Ort::Value tensor = Ort::Value::CreateTensor<float>(
        memory, const_cast<float *>(input.data()), input.size(), shape.data(),
        shape.size());
    auto output = session.Run(Ort::RunOptions{nullptr}, inputNames, &tensor, 1,
                              outputNames, 1);
    return std::move(output.front());
}

struct DetectorInput
{
    std::vector<float> values;
    int contentWidth = 0;
    int contentHeight = 0;
};

struct PixDeleter
{
    void operator()(PIX *pix) const
    {
        pixDestroy(&pix);
    }
};

struct PtaDeleter
{
    void operator()(PTA *pta) const
    {
        ptaDestroy(&pta);
    }
};

using Pix = std::unique_ptr<PIX, PixDeleter>;
using Pta = std::unique_ptr<PTA, PtaDeleter>;

std::vector<float> scaledTensor(PIX *source, int contentWidth,
                                int contentHeight, int width, int height)
{
    Pix scaled(pixScaleToSize(source, contentWidth, contentHeight));
    if (!scaled || pixGetWidth(scaled.get()) != contentWidth ||
        pixGetHeight(scaled.get()) != contentHeight ||
        pixGetDepth(scaled.get()) != 32)
    {
        throw std::runtime_error("failed to resize OCR image");
    }
    const size_t plane = static_cast<size_t>(width) * height;
    std::vector<float> values(plane * 3, -1.0F);
    const auto *pixels = pixGetData(scaled.get());
    const int stride = pixGetWpl(scaled.get());
    for (int y = 0; y < contentHeight; ++y) {
        for (int x = 0; x < contentWidth; ++x) {
            l_int32 red = 0, green = 0, blue = 0;
            extractRGBValues(pixels[y * stride + x], &red, &green, &blue);
            const size_t offset = static_cast<size_t>(y) * width + x;
            values[offset] = blue / 127.5F - 1.0F;
            values[plane + offset] = green / 127.5F - 1.0F;
            values[2 * plane + offset] = red / 127.5F - 1.0F;
        }
    }
    return values;
}

DetectorInput detectorInput(PIX *image, int height, int width)
{
    const int sourceWidth = pixGetWidth(image),
              sourceHeight = pixGetHeight(image);
    const double scale = std::min(width / static_cast<double>(sourceWidth),
                                  height / static_cast<double>(sourceHeight));
    const int contentWidth =
        std::clamp(static_cast<int>(std::round(sourceWidth * scale)), 1, width);
    const int contentHeight = std::clamp(
        static_cast<int>(std::round(sourceHeight * scale)), 1, height);
    return {scaledTensor(image, contentWidth, contentHeight, width, height),
            contentWidth, contentHeight};
}

RecognitionInput recognizerInput(PIX *source)
{
    constexpr int height = 48, maxWidth = 1600;
    const int sourceWidth = pixGetWidth(source),
              sourceHeight = pixGetHeight(source);
    if (sourceWidth <= 0 || sourceHeight <= 0) {
        throw std::runtime_error("invalid PP-OCRv6 recognition crop");
    }
    int width = std::clamp(
        static_cast<int>(std::ceil(sourceWidth * height /
                                   static_cast<double>(sourceHeight))),
        1, maxWidth);
    width = std::min(maxWidth, (width + 3) / 4 * 4);
    return {scaledTensor(source, width, height, width, height), width};
}

std::vector<float> classifierInput(PIX *source)
{
    constexpr int height = 48, width = 192;
    const int contentWidth = std::clamp(
        static_cast<int>(std::ceil(pixGetWidth(source) * height /
                                   static_cast<double>(pixGetHeight(source)))),
        1, width);
    return scaledTensor(source, contentWidth, height, width, height);
}

Pix perspectiveTextCrop(PIX *image, const std::array<OcrPoint, 4> &quad)
{
    const auto distance = [](const OcrPoint &a, const OcrPoint &b) {
        return std::hypot(a.x - b.x, a.y - b.y);
    };
    const float topWidth = distance(quad[1], quad[0]);
    const float bottomWidth = distance(quad[2], quad[3]);
    const float leftHeight = distance(quad[3], quad[0]);
    const float rightHeight = distance(quad[2], quad[1]);
    const int width =
        std::clamp(static_cast<int>(std::round(
                       std::max(topWidth, bottomWidth) * 48.0F /
                       std::max(1.0F, std::max(leftHeight, rightHeight)))),
                   8, 1600);

    Pta destination(ptaCreate(4)), source(ptaCreate(4));
    if (!destination || !source) {
        throw std::runtime_error("failed to allocate OCR transform points");
    }
    ptaAddPt(destination.get(), 0, 0);
    ptaAddPt(destination.get(), static_cast<float>(width - 1), 0);
    ptaAddPt(destination.get(), static_cast<float>(width - 1), 47);
    ptaAddPt(destination.get(), 0, 47);
    for (const auto &p : quad) {
        ptaAddPt(source.get(), p.x, p.y);
    }
    l_float32 *coeffs = nullptr;
    if (getProjectiveXformCoeffs(destination.get(), source.get(), &coeffs) ||
        !coeffs)
    {
        throw std::runtime_error("invalid OCR perspective transform");
    }
    std::unique_ptr<l_float32, decltype(&lept_free)> transform(coeffs,
                                                               &lept_free);
    Pix crop(pixCreate(width, 48, 32));
    if (!crop) {
        throw std::runtime_error("failed to allocate OCR crop");
    }
    const int sourceWidth = pixGetWidth(image),
              sourceHeight = pixGetHeight(image);
    const int sourceStride = pixGetWpl(image),
              outputStride = pixGetWpl(crop.get());
    const auto *sourcePixels = pixGetData(image);
    auto *outputPixels = pixGetData(crop.get());
    for (int y = 0; y < 48; ++y) {
        for (int x = 0; x < width; ++x) {
            l_float32 sx = 0, sy = 0;
            if (projectiveXformPt(coeffs, x, y, &sx, &sy) ||
                !std::isfinite(sx) || !std::isfinite(sy))
            {
                throw std::runtime_error("invalid OCR perspective coordinate");
            }
            sx = std::clamp(sx, 0.0F, static_cast<float>(sourceWidth - 1));
            sy = std::clamp(sy, 0.0F, static_cast<float>(sourceHeight - 1));
            const int x0 = static_cast<int>(sx), y0 = static_cast<int>(sy);
            const int x1 = std::min(x0 + 1, sourceWidth - 1);
            const int y1 = std::min(y0 + 1, sourceHeight - 1);
            const float fx = sx - x0, fy = sy - y0;
            const std::array<l_uint32, 4> samples = {
                sourcePixels[y0 * sourceStride + x0],
                sourcePixels[y0 * sourceStride + x1],
                sourcePixels[y1 * sourceStride + x0],
                sourcePixels[y1 * sourceStride + x1]};
            std::array<float, 3> channels{};
            const std::array<float, 4> weights = {
                (1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy};
            for (size_t i = 0; i < samples.size(); ++i) {
                l_int32 r = 0, g = 0, b = 0;
                extractRGBValues(samples[i], &r, &g, &b);
                channels[0] += r * weights[i];
                channels[1] += g * weights[i];
                channels[2] += b * weights[i];
            }
            l_uint32 pixel = 0;
            composeRGBPixel(static_cast<int>(std::round(channels[0])),
                            static_cast<int>(std::round(channels[1])),
                            static_cast<int>(std::round(channels[2])), &pixel);
            outputPixels[y * outputStride + x] = pixel;
        }
    }
    return crop;
}

std::optional<AngleResult> classifyAngle(Ort::Session &session, PIX *crop)
{
    const auto input = classifierInput(crop);
    const auto output = runModel(session, input, {1, 3, 48, 192});
    const auto shape = output.GetTensorTypeAndShapeInfo().GetShape();
    if (shape.size() != 2 || shape[0] != 1 || shape[1] < 2) {
        return std::nullopt;
    }
    const float *values = output.GetTensorData<float>();
    const float maxValue = std::max(values[0], values[1]);
    const float exp0 = std::exp(values[0] - maxValue);
    const float exp1 = std::exp(values[1] - maxValue);
    const float confidence = exp1 / (exp0 + exp1);
    return AngleResult{confidence >= 0.9F && values[1] > values[0]};
}

RecognitionResult decodeRecognition(const Ort::Value &output,
                                    const std::vector<std::string> &dictionary)
{
    const auto shape = output.GetTensorTypeAndShapeInfo().GetShape();
    if (shape.size() != 3 || shape[0] != 1 || shape[2] <= 1) {
        throw std::runtime_error("unexpected PP-OCRv6 recognition output");
    }

    const int64_t steps = shape[1];
    const int64_t classes = shape[2];
    const float *values = output.GetTensorData<float>();
    RecognitionResult result;
    int64_t previous = -1;
    float selectedScore = 0.0F;
    int selectedCount = 0;
    for (int64_t step = 0; step < steps; ++step) {
        const float *row = values + step * classes;
        const auto best = std::max_element(row, row + classes);
        const int64_t index = std::distance(row, best);
        if (index != previous && index > 0 &&
            index <= static_cast<int64_t>(dictionary.size()) + 1)
        {
            if (index == static_cast<int64_t>(dictionary.size()) + 1) {
                result.text += ' ';
            }
            else {
                result.text += dictionary[static_cast<size_t>(index - 1)];
            }
            selectedScore += *best;
            ++selectedCount;
        }
        previous = index;
    }
    result.score = selectedCount == 0 ? 0.0F : selectedScore / selectedCount;
    return result;
}

std::vector<std::string> loadDictionary(const std::filesystem::path &path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("cannot open PP-OCRv6 dictionary");
    }
    std::vector<std::string> dictionary;
    std::string line;
    while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        dictionary.push_back(std::move(line));
    }
    return dictionary;
}

void trimResult(TextBox &box, const RecognitionResult &result)
{
    box.text = result.text;
    while (!box.text.empty() && box.text.back() == ' ') {
        box.text.pop_back();
    }
    const auto first = box.text.find_first_not_of(' ');
    if (first != std::string::npos && first > 0) {
        box.text.erase(0, first);
    }
    box.recognitionScore = result.score;
}

std::vector<TextBox> detectText(Ort::Session &session, PIX *image,
                                int inputHeight, int inputWidth)
{
    const auto input = detectorInput(image, inputHeight, inputWidth);
    const auto output =
        runModel(session, input.values, {1, 3, inputHeight, inputWidth});
    const auto shape = output.GetTensorTypeAndShapeInfo().GetShape();
    if (shape.size() != 4 || shape[0] != 1 || shape[1] != 1) {
        throw std::runtime_error("unexpected PP-OCRv6 detector output");
    }

    const int mapHeight = static_cast<int>(shape[2]);
    const int mapWidth = static_cast<int>(shape[3]);
    const float *probability = output.GetTensorData<float>();
    const double scaleX = pixGetWidth(image) /
                          static_cast<double>(input.contentWidth) * inputWidth /
                          static_cast<double>(mapWidth);
    const double scaleY = pixGetHeight(image) /
                          static_cast<double>(input.contentHeight) *
                          inputHeight / static_cast<double>(mapHeight);
    const auto detections = detectOcrRegions(
        std::span<const float>(probability,
                               static_cast<size_t>(mapWidth) * mapHeight),
        mapWidth, mapHeight);
    std::vector<TextBox> boxes;
    boxes.reserve(detections.size());
    for (const auto &detection : detections) {
        TextBox box;
        for (size_t i = 0; i < box.quad.size(); ++i) {
            box.quad[i] = OcrPoint(
                std::clamp(detection.quad[i].x * static_cast<float>(scaleX),
                           0.0F, static_cast<float>(pixGetWidth(image) - 1)),
                std::clamp(detection.quad[i].y * static_cast<float>(scaleY),
                           0.0F, static_cast<float>(pixGetHeight(image) - 1)));
        }
        box.detectionScore = detection.score;
        boxes.push_back(std::move(box));
    }

    std::sort(boxes.begin(), boxes.end(),
              [](const TextBox &a, const TextBox &b) {
                  const float aTop =
                      std::min_element(a.quad.begin(), a.quad.end(),
                                       [](const auto &left, const auto &right) {
                                           return left.y < right.y;
                                       })
                          ->y;
                  const float bTop =
                      std::min_element(b.quad.begin(), b.quad.end(),
                                       [](const auto &left, const auto &right) {
                                           return left.y < right.y;
                                       })
                          ->y;
                  if (std::abs(aTop - bTop) > 10.0F) {
                      return aTop < bTop;
                  }
                  return a.quad[0].x < b.quad[0].x;
              });
    return boxes;
}

} // namespace

struct PpOcrService::Impl
{
    Ort::Env environment{ORT_LOGGING_LEVEL_WARNING, "zenny-ppocrv6"};
    std::unique_ptr<Ort::Session> detector;
    std::unique_ptr<Ort::Session> recognizer;
    std::unique_ptr<Ort::Session> classifier;
    std::vector<std::string> dictionary;
    PpOcrResult recognize(PIX *image);
};

PpOcrService::PpOcrService(const std::filesystem::path &modelDir)
    : m_impl(std::make_unique<Impl>())
{
    const auto keys = std::filesystem::exists(modelDir / "ppocrv6_keys2.txt")
                          ? modelDir / "ppocrv6_keys2.txt"
                          : modelDir / "ppocrv6_keys.txt";
    const auto detector = modelDir / "det.onnx";
    const auto recognizer = modelDir / "rec.onnx";
    if (!std::filesystem::is_regular_file(detector) ||
        !std::filesystem::is_regular_file(recognizer) ||
        !std::filesystem::is_regular_file(keys))
    {
        throw std::runtime_error("PP-OCRv6 model files are missing under " +
                                 modelDir.string());
    }
    m_impl->detector = std::make_unique<Ort::Session>(
        m_impl->environment, detector.c_str(), sessionOptions());
    m_impl->recognizer = std::make_unique<Ort::Session>(
        m_impl->environment, recognizer.c_str(), sessionOptions());
    const auto classifier = modelDir / "cls.onnx";
    if (std::filesystem::exists(classifier)) {
        m_impl->classifier = std::make_unique<Ort::Session>(
            m_impl->environment, classifier.c_str(), sessionOptions());
    }
    m_impl->dictionary = loadDictionary(keys);
}

PpOcrService::~PpOcrService() = default;

PpOcrResult PpOcrService::recognize(std::span<const std::uint8_t> encoded)
{
    if (encoded.empty()) {
        throw std::runtime_error("empty image");
    }
    int format = 0, width = 0, height = 0;
    if (pixReadHeaderMem(encoded.data(), encoded.size(), &format, &width,
                         &height, nullptr, nullptr, nullptr) ||
        width <= 0 || height <= 0)
    {
        throw std::runtime_error("unsupported or invalid image");
    }
    if (static_cast<std::uint64_t>(width) * height > 40000000) {
        throw std::runtime_error("image dimensions exceed limit");
    }
    Pix decoded(pixReadMem(encoded.data(), encoded.size()));
    if (!decoded) {
        throw std::runtime_error("unsupported or invalid image");
    }
    Pix image(pixConvertTo32(decoded.get()));
    if (!image) {
        throw std::runtime_error("failed to convert image to RGB");
    }
    return m_impl->recognize(image.get());
}

PpOcrResult PpOcrService::recognizeRgba(std::span<const std::uint8_t> pixels,
                                        int width, int height,
                                        std::size_t stride)
{
    if (width <= 0 || height <= 0 ||
        static_cast<std::uint64_t>(width) * height > 40000000 ||
        stride < static_cast<std::size_t>(width) * 4 ||
        stride > pixels.size() / static_cast<std::size_t>(height))
    {
        throw std::runtime_error("invalid or oversized RGBA image");
    }
    Pix image(pixCreate(width, height, 32));
    if (!image) {
        throw std::runtime_error("failed to allocate OCR image");
    }
    auto *data = pixGetData(image.get());
    const int wordsPerLine = pixGetWpl(image.get());
    for (int y = 0; y < height; ++y) {
        const auto *source =
            pixels.data() + static_cast<std::size_t>(y) * stride;
        auto *destination = data + static_cast<std::size_t>(y) * wordsPerLine;
        for (int x = 0; x < width; ++x) {
            const auto *pixel = source + static_cast<std::size_t>(x) * 4;
            destination[x] = (static_cast<l_uint32>(pixel[0]) << 24) |
                             (static_cast<l_uint32>(pixel[1]) << 16) |
                             (static_cast<l_uint32>(pixel[2]) << 8);
        }
    }
    return m_impl->recognize(image.get());
}

PpOcrResult PpOcrService::Impl::recognize(PIX *image)
{
    auto boxes = detectText(*detector, image, 672, 960);
    PpOcrResult result;
    result.width = pixGetWidth(image);
    result.height = pixGetHeight(image);
    for (auto &box : boxes) {
        Pix crop = perspectiveTextCrop(image, box.quad);
        Pix rotated;
        PIX *orientedCrop = crop.get();
        if (classifier) {
            const auto angle = classifyAngle(*classifier, crop.get());
            if (angle && angle->rotate180) {
                rotated.reset(pixRotate180(nullptr, crop.get()));
                if (!rotated) {
                    throw std::runtime_error("failed to rotate OCR crop");
                }
                orientedCrop = rotated.get();
            }
        }
        const auto input = recognizerInput(orientedCrop);
        const auto output =
            runModel(*recognizer, input.values, {1, 3, 48, input.width});
        trimResult(box, decodeRecognition(output, dictionary));
        if (box.text.empty()) {
            continue;
        }
        if (!result.text.empty()) {
            result.text += '\n';
        }
        result.text += box.text;
        float left = box.quad[0].x, top = box.quad[0].y, right = left,
              bottom = top;
        for (const auto &point : box.quad) {
            left = std::min(left, point.x);
            top = std::min(top, point.y);
            right = std::max(right, point.x);
            bottom = std::max(bottom, point.y);
        }
        result.regions.push_back(
            {box.text, left, top, right - left, bottom - top});
    }
    return result;
}

PpOcrService &OcrModelCache::get(const std::filesystem::path &modelDir)
{
    if (!m_service || m_modelDir != modelDir) {
        auto next = std::make_unique<PpOcrService>(modelDir);
        m_service = std::move(next);
        m_modelDir = modelDir;
    }
    return *m_service;
}

void OcrModelCache::load(const std::filesystem::path &modelDir)
{
    std::lock_guard lock(m_mutex);
    get(modelDir);
}

PpOcrResult OcrModelCache::recognize(const std::filesystem::path &modelDir,
                                     std::span<const std::uint8_t> encoded)
{
    std::lock_guard lock(m_mutex);
    return get(modelDir).recognize(encoded);
}

PpOcrResult OcrModelCache::recognizeRgba(const std::filesystem::path &modelDir,
                                         std::span<const std::uint8_t> pixels,
                                         int width, int height,
                                         std::size_t stride)
{
    std::lock_guard lock(m_mutex);
    return get(modelDir).recognizeRgba(pixels, width, height, stride);
}
} // namespace zenny::core
