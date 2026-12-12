#include "../single_instance.h"

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>

namespace zenny::gui
{
namespace
{
std::string waylandSocketPath()
{
    const char *display = std::getenv("WAYLAND_DISPLAY");
    if (!display || !display[0]) {
        return {};
    }
    if (display[0] == '/') {
        return display;
    }
    const char *runtimeDir = std::getenv("XDG_RUNTIME_DIR");
    if (!runtimeDir || !runtimeDir[0]) {
        return {};
    }
    return std::string(runtimeDir) + "/" + display;
}
} // namespace

SingleInstance::SingleInstance()
{
    m_socket = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (m_socket < 0) {
        return;
    }
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    m_sessionSocketPath = waylandSocketPath();
    struct stat sessionSocketStat {};
    const bool hasSessionSocket = !m_sessionSocketPath.empty() &&
                                  stat(m_sessionSocketPath.c_str(),
                                       &sessionSocketStat) == 0;
    if (hasSessionSocket) {
        m_sessionSocketDevice = sessionSocketStat.st_dev;
        m_sessionSocketInode = sessionSocketStat.st_ino;
    }
    const int length = hasSessionSocket
                           ? std::snprintf(
                                 address.sun_path + 1,
                                 sizeof(address.sun_path) - 1,
                                 "zenny-gui-%lu-%llx-%llx",
                                 static_cast<unsigned long>(getuid()),
                                 static_cast<unsigned long long>(
                                     m_sessionSocketDevice),
                                 static_cast<unsigned long long>(
                                     m_sessionSocketInode))
                           : std::snprintf(
                                 address.sun_path + 1,
                                 sizeof(address.sun_path) - 1, "zenny-gui-%lu",
                                 static_cast<unsigned long>(getuid()));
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
        std::string message{"A"};
        if (const char *token = std::getenv("XDG_ACTIVATION_TOKEN")) {
            message += token;
            unsetenv("XDG_ACTIVATION_TOKEN");
        }
        if (sendto(m_socket, message.data(), message.size(), 0,
                   reinterpret_cast<sockaddr *>(&address), size) ==
            static_cast<ssize_t>(message.size()))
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

bool SingleInstance::takeActivation(std::string &token)
{
    bool received = false;
    char buffer[4096];
    auto size = recv(m_socket, buffer, sizeof(buffer), 0);
    while (size > 0) {
        received = true;
        if (buffer[0] == 'A') {
            token.assign(buffer + 1, static_cast<size_t>(size - 1));
        }
        size = recv(m_socket, buffer, sizeof(buffer), 0);
    }
    return received;
}

bool SingleInstance::sessionAlive() const
{
    if (m_sessionSocketPath.empty() || m_sessionSocketInode == 0) {
        return true;
    }
    struct stat current {};
    return stat(m_sessionSocketPath.c_str(), &current) == 0 &&
           static_cast<uint64_t>(current.st_dev) == m_sessionSocketDevice &&
           static_cast<uint64_t>(current.st_ino) == m_sessionSocketInode;
}
} // namespace zenny::gui
