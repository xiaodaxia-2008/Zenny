#include "../screen_snap.h"

namespace zenny::core
{
std::vector<SnapWindow> enumerateSnapWindows(std::uintptr_t)
{
    return {};
}

std::vector<std::vector<ScreenRect>>
collectSnapElements(const std::vector<SnapWindow> &windows,
                    const std::atomic_bool &)
{
    return std::vector<std::vector<ScreenRect>>(windows.size());
}
} // namespace zenny::core
