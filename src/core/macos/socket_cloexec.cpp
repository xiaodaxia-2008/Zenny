#include "../socket_cloexec.h"
#include <fcntl.h>

namespace zenny::core
{
void setCloseOnExec(std::intptr_t socket)
{
    const auto fd = static_cast<int>(socket);
    if (fd < 0) {
        return;
    }
    const auto flags = ::fcntl(fd, F_GETFD);
    if (flags < 0) {
        return;
    }
    (void)::fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}
} // namespace zenny::core
