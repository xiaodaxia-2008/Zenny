#include "../screen_capture.h"

namespace zenny::core
{
std::expected<std::vector<std::uint8_t>, std::string> captureContextWindow()
{
    return std::unexpected("desktop capture is not supported on macOS");
}

std::expected<std::string, std::string> readContextWindowText()
{
    return std::unexpected("UIA context text is not supported on macOS");
}
} // namespace zenny::core
