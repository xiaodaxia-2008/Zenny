#pragma once
#include <cstdint>
#include <expected>
#include <string>
#include <vector>

namespace zenny::core
{
// Captures the visible rectangle of the top-level window under the cursor as
// BMP.
std::expected<std::vector<std::uint8_t>, std::string> captureContextWindow();
} // namespace zenny::core
