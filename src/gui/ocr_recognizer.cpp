#include "ocr_recognizer.h"
#ifdef ZENNY_HAS_PPOCRV6
#include "ppocrv6_ocr_recognizer.h"
#endif

namespace zenny
{

OcrRecognizer::OcrRecognizer(QObject *parent) : QObject(parent)
{
}

OcrRecognizer::~OcrRecognizer() = default;

QCoro::Task<OcrResult> OcrRecognizer::recognizeDetailed(const QImage &image)
{
    OcrResult result;
    result.text = co_await recognizeText(image);
    co_return result;
}

std::expected<std::unique_ptr<OcrRecognizer>, QString>
OcrRecognizer::createFromPreset(const OcrPreset &preset, QObject *parent)
{
#ifdef ZENNY_HAS_PPOCRV6
    if (preset.type == "PpOcrV6") {
        return std::make_unique<PpOcrV6OcrRecognizer>(parent);
    }
#endif

    return std::unexpected(QStringLiteral("Unsupported OCR type: %1")
                               .arg(QString::fromStdString(preset.type)));
}

} // namespace zenny
