#include "clean_text.h"
#include "../core/text_filter.h"

namespace zenny
{
QString extractOcrWords(const QString &text)
{
    const auto result = core::extractOcrWords(text.toUtf8().toStdString());
    return result ? QString::fromUtf8(*result) : QString{};
}

QString extractEnglishWords(const QString &text)
{
    return QString::fromUtf8(
        core::extractEnglishWords(text.toUtf8().toStdString()));
}
} // namespace zenny
