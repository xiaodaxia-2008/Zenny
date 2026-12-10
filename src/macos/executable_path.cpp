#include "../core/executable_path.h"
#include <cstdint>
#include <mach-o/dyld.h>
#include <vector>

namespace zenny::core
{
std::expected<std::filesystem::path, std::string> executablePath()
{
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> buffer(size);
    if (!size || _NSGetExecutablePath(buffer.data(), &size) != 0) {
        return std::unexpected("cannot find executable path");
    }
    std::error_code error;
    auto path = std::filesystem::canonical(buffer.data(), error);
    if (error) {
        return std::unexpected(error.message());
    }
    return path;
}
} // namespace zenny::core
