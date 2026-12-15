#include "executable_path.h"

// Boost.DLL reads the location of the running program; with this it gives a
// std::filesystem path instead of a boost::filesystem one.
#define BOOST_DLL_USE_STD_FS
#include <boost/dll/runtime_symbol_info.hpp>

namespace zenny::core
{
std::expected<std::filesystem::path, std::string> executablePath()
{
    std::error_code error;
    const std::filesystem::path path = boost::dll::program_location(error);
    if (error || path.empty()) {
        return std::unexpected(
            error ? error.message()
                  : std::string("cannot find executable path"));
    }
    return path;
}
} // namespace zenny::core
