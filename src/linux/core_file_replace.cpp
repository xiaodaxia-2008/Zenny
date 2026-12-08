#include "../core/file_replace.h"
#include <system_error>

namespace zenny::core
{
bool replaceFile(const std::filesystem::path &source,
                 const std::filesystem::path &destination, std::string &error)
{
    std::error_code ec;
    std::filesystem::rename(source, destination, ec);
    if (!ec) return true;
    error = ec.message();
    return false;
}
}
