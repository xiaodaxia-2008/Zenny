#include "ppocrv6_ocr_recognizer.h"
#include "../core/ocr_service.h"
#include "logging.h"

#include <QCoreApplication>
#include <QCoro/QCoroFuture>
#include <QFileInfo>
#include <QPromise>
#include <QThreadPool>
#include <filesystem>
#include <span>

namespace zenny
{
struct PpOcrV6OcrRecognizer::Impl
{
    core::OcrModelCache service;
};

PpOcrV6OcrRecognizer::PpOcrV6OcrRecognizer(QObject *parent)
    : OcrRecognizer(parent), m_impl(std::make_unique<Impl>())
{
}

PpOcrV6OcrRecognizer::~PpOcrV6OcrRecognizer() = default;

QString PpOcrV6OcrRecognizer::modelDir() const
{
    return QCoreApplication::applicationDirPath() +
           QStringLiteral("/models/ppocrv6_small");
}

bool PpOcrV6OcrRecognizer::isAvailable() const
{
    const QString dir = modelDir();
    return QFileInfo::exists(dir + QStringLiteral("/det.onnx")) &&
           QFileInfo::exists(dir + QStringLiteral("/rec.onnx")) &&
           (QFileInfo::exists(dir + QStringLiteral("/ppocrv6_keys2.txt")) ||
            QFileInfo::exists(dir + QStringLiteral("/ppocrv6_keys.txt")));
}

bool PpOcrV6OcrRecognizer::ensureInitialized()
{
    if (m_initialized.load(std::memory_order_acquire)) {
        return true;
    }
    std::lock_guard lock(m_initMutex);
    if (m_initialized.load(std::memory_order_relaxed)) {
        return true;
    }
    if (!isAvailable()) {
        SPDLOG_WARN("PP-OCRv6 Small: model files are unavailable in {}",
                    modelDir().toStdString());
        return false;
    }
    try {
        const QByteArray path = modelDir().toUtf8();
        m_impl->service.load(std::filesystem::u8path(path.constData()));
        m_initialized.store(true, std::memory_order_release);
        return true;
    }
    catch (const std::exception &error) {
        SPDLOG_ERROR("PP-OCRv6 Small: initialization failed: {}", error.what());
        return false;
    }
}

OcrResult PpOcrV6OcrRecognizer::recognizeWithPpOcr(const QImage &image)
{
    if (image.isNull() || !ensureInitialized()) {
        return {};
    }
    const auto rgba = image.convertToFormat(QImage::Format_RGBA8888);
    if (rgba.isNull()) {
        throw std::runtime_error("failed to convert OCR image");
    }
    const auto dir = modelDir().toUtf8();
    const auto output = m_impl->service.recognizeRgba(
        std::filesystem::u8path(dir.constData()),
        {rgba.constBits(), static_cast<std::size_t>(rgba.sizeInBytes())},
        rgba.width(), rgba.height(),
        static_cast<std::size_t>(rgba.bytesPerLine()));
    OcrResult result;
    result.text = QString::fromUtf8(output.text);
    for (const auto &region : output.regions) {
        result.blocks.append(
            {QString::fromUtf8(region.text),
             QRectF(region.x, region.y, region.width, region.height)});
    }
    return result;
}

QCoro::Task<OcrResult>
PpOcrV6OcrRecognizer::recognizeDetailed(const QImage &image)
{
    if (image.isNull()) {
        co_return OcrResult{};
    }
    QPromise<OcrResult> promise;
    promise.start();
    auto future = promise.future();
    const QImage imageCopy = image.copy();
    QThreadPool::globalInstance()->start(
        [this, imageCopy, promise = std::move(promise)]() mutable {
            OcrResult result;
            try {
                result = recognizeWithPpOcr(imageCopy);
            }
            catch (const std::exception &error) {
                SPDLOG_WARN("PP-OCRv6 Small: recognition failed: {}",
                            error.what());
            }
            promise.addResult(result);
            promise.finish();
        });
    co_return co_await future;
}

QCoro::Task<QString> PpOcrV6OcrRecognizer::recognizeText(const QImage &image)
{
    const OcrResult result = co_await recognizeDetailed(image);
    co_return result.text;
}
} // namespace zenny
