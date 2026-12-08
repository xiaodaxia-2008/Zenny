#include "../core/file_replace.h"
#include <windows.h>
#include <system_error>

namespace zenny::core
{
bool replaceFile(const std::filesystem::path &source,
                 const std::filesystem::path &destination, std::string &error)
{
    if (MoveFileExW(source.c_str(), destination.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    error = std::system_category().message(static_cast<int>(GetLastError()));
    return false;
}
}
