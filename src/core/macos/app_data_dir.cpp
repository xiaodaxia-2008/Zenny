#include "../app_data_dir.h"

#include <cstdlib>

namespace zenny::core
{
std::filesystem::path appDataDir()
{
    if (const char *overrideDir = std::getenv("ZENNY_DATA_DIR");
        overrideDir && *overrideDir)
    {
        return std::filesystem::path(overrideDir).lexically_normal();
    }
    if (const char *home = std::getenv("HOME"); home && *home) {
        return std::filesystem::path(home) / "Library" / "Application Support" /
               "Zenny";
    }
    return std::filesystem::current_path() / ".ZennyData";
}
} // namespace zenny::core
