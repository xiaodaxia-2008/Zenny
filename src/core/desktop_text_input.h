#pragma once

#include <expected>
#include <string>
#include <string_view>

namespace zenny::core
{
std::expected<void, std::string> typeTextToActiveWindow(std::string_view utf8);
} // namespace zenny::core
