#include "../core/selection_revision.h"
namespace zenny::core
{
std::expected<void, std::string> reviseActiveSelection(
    const std::function<std::expected<std::string, std::string>(std::string_view)> &, TextOutputOptions)
{
    return std::unexpected("selection revision is not supported on Linux");
}
}
