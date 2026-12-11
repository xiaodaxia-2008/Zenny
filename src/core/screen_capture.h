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
// Extracts readable text from the focused window via the platform accessibility
// tree (when supported) so OCR can be skipped.
std::expected<std::string, std::string> readContextWindowText();
} // namespace zenny::core
