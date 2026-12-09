#include "../core/screen_capture.h"

namespace zenny::core
{
std::expected<std::vector<std::uint8_t>, std::string> captureContextWindow()
{
    return std::unexpected("desktop capture is not supported on macOS");
}
} // namespace zenny::core
