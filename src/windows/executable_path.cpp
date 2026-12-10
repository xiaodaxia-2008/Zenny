#include "../core/executable_path.h"
#include <vector>
#include <windows.h>

namespace zenny::core
{
std::expected<std::filesystem::path, std::string> executablePath()
{
    std::vector<wchar_t> buffer(512);
    while (buffer.size() <= 32768) {
        const auto length = GetModuleFileNameW(
            nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (!length) {
            return std::unexpected("cannot find executable path");
        }
        if (length < buffer.size()) {
            return std::filesystem::path(std::wstring(buffer.data(), length));
        }
        buffer.resize(buffer.size() * 2);
    }
    return std::unexpected("executable path is too long");
}
} // namespace zenny::core
