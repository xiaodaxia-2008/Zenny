#pragma once
#include <string_view>

namespace zenny::core
{
bool isChineseOcrStopWord(std::string_view word);
bool isEnglishOcrStopWord(std::string_view word);
} // namespace zenny::core
