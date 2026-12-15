#include "../single_instance.h"

namespace zenny::gui
{
bool SingleInstance::sessionAlive() const
{
    // A Windows session ends with its processes: there is nothing to watch.
    return true;
}
} // namespace zenny::gui
