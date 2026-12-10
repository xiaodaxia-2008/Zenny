#include "../core/executable_path.h"
#include <unistd.h>
#include <vector>

namespace zenny::core
{
std::expected<std::filesystem::path, std::string> executablePath()
{
    std::vector<char> buffer(512);
    while (buffer.size() <= 65536) {
        const auto length =
            readlink("/proc/self/exe", buffer.data(), buffer.size());
        if (length < 0) {
            return std::unexpected("cannot find executable path");
        }
        if (static_cast<std::size_t>(length) < buffer.size()) {
            return std::filesystem::path(std::string(buffer.data(), length));
        }
        buffer.resize(buffer.size() * 2);
    }
    return std::unexpected("executable path is too long");
}
} // namespace zenny::core
