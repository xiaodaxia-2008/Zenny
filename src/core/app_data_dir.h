#pragma once

#include <filesystem>

namespace zenny::core
{
// Returns the per-user writable data directory shared by Zenny GUI and
// Zenny (honors ZENNY_DATA_DIR when set).
std::filesystem::path appDataDir();
} // namespace zenny::core
