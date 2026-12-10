#pragma once
#include "desktop_text_input.h"
#include <expected>
#include <functional>
#include <string>
#include <string_view>

namespace zenny::core
{
// Reads a selection, performs the callback, and replaces it only while the
// same window, focus, selection, and user input generation remain unchanged.
std::expected<void, std::string>
reviseActiveSelection(const std::function<std::expected<std::string, std::string>(std::string_view)> &revise,
                      TextOutputOptions options);
}
