#include "../core/desktop_paste.h"

namespace zenny::core
{
std::expected<void, std::string> sendPasteShortcut()
{
    return std::unexpected("XTest support is unavailable");
}
} // namespace zenny::core
