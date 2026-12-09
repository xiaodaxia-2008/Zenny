#include "../core/desktop_text_input.h"

namespace zenny::core
{
std::expected<void, std::string> typeTextToActiveWindow(std::string_view)
{
    return std::unexpected("direct text input is not supported on Linux");
}
} // namespace zenny::core
