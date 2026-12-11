#include "../single_instance.h"

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>

namespace zenny::gui
{
SingleInstance::SingleInstance()
{
    m_socket = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (m_socket < 0) {
        return;
    }
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const int length =
        std::snprintf(address.sun_path + 1, sizeof(address.sun_path) - 1,
                      "zenny-gui-%lu", static_cast<unsigned long>(getuid()));
    if (length < 0 ||
        static_cast<size_t>(length) >= sizeof(address.sun_path) - 1)
    {
        return;
    }
    const auto size =
        static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + length);
    if (bind(m_socket, reinterpret_cast<sockaddr *>(&address), size) == 0) {
        m_state = State::Primary;
    }
    else if (errno == EADDRINUSE) {
        const char message = 'A';
        if (sendto(m_socket, &message, 1, 0,
                   reinterpret_cast<sockaddr *>(&address), size) == 1)
        {
            m_state = State::Existing;
        }
    }
}

SingleInstance::~SingleInstance()
{
    if (m_socket >= 0) {
        close(m_socket);
    }
}

bool SingleInstance::takeActivation()
{
    bool received = false;
    char buffer[64];
    while (recv(m_socket, buffer, sizeof(buffer), 0) > 0) {
        received = true;
    }
    return received;
}
} // namespace zenny::gui
