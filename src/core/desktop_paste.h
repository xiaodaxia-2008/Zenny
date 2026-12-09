#pragma once

#include <expected>
#include <string>

namespace zenny::core
{
// Send the platform clipboard paste shortcut to the currently focused app.
std::expected<void, std::string> sendPasteShortcut();
} // namespace zenny::core
