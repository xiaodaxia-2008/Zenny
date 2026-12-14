#include "../socket_cloexec.h"
#include <windows.h>

namespace zenny::core
{
void setCloseOnExec(std::intptr_t socket)
{
    if (socket <= 0) {
        return;
    }
    (void)SetHandleInformation(reinterpret_cast<HANDLE>(socket),
                               HANDLE_FLAG_INHERIT, 0);
}
} // namespace zenny::core
