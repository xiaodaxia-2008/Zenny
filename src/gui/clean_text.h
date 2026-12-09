#pragma once

#include <QString>

namespace zenny
{

/// Extract meaningful terms (proper nouns, file names, abbreviations, etc.)
/// from raw OCR recognition text, filtering out noise artifacts.
QString extractOcrWords(const QString &text);

/// Filter OCR text keeping only English words: maximal runs of ASCII letters
/// with at least 3 letters. Chinese words and all other content (numbers,
/// punctuation, other-script text) are removed. Words are joined with spaces.
QString extractEnglishWords(const QString &text);

} // namespace zenny
