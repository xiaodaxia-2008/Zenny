#include "../core/screen_capture.h"
#include "logging.h"
#include "ocr_recognizer.h"

namespace zenny
{
QImage OcrRecognizer::captureContextImage() const
{
    const auto image = core::captureContextWindow();
    if (!image) {
        SPDLOG_WARN("Context capture failed: {}", image.error());
        return {};
    }
    return QImage::fromData(image->data(), image->size(), "BMP");
}
} // namespace zenny
