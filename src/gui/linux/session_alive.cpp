#include "../single_instance.h"

#include <sys/stat.h>

#include <cstdlib>
#include <string>

namespace zenny::gui
{
namespace
{
struct SessionSocket
{
    std::string path;
    unsigned long long device = 0;
    unsigned long long inode = 0;
};

// The socket of the Wayland compositor this process runs in, as it was when
// first looked at: a restarted session has a new one (other inode).
const SessionSocket &watchedSession()
{
    static const SessionSocket session = [] {
        SessionSocket watched;
        const char *display = std::getenv("WAYLAND_DISPLAY");
        if (!display || !display[0]) {
            return watched;
        }
        if (display[0] == '/') {
            watched.path = display;
        }
        else if (const char *runtimeDir = std::getenv("XDG_RUNTIME_DIR");
                 runtimeDir && runtimeDir[0])
        {
            watched.path = std::string(runtimeDir) + "/" + display;
        }
        struct stat status{};
        if (!watched.path.empty() && stat(watched.path.c_str(), &status) == 0) {
            watched.device = static_cast<unsigned long long>(status.st_dev);
            watched.inode = static_cast<unsigned long long>(status.st_ino);
        }
        return watched;
    }();
    return session;
}
} // namespace

bool SingleInstance::sessionAlive() const
{
    const SessionSocket &session = watchedSession();
    if (session.path.empty() || session.inode == 0) {
        return true;
    }
    struct stat current{};
    return stat(session.path.c_str(), &current) == 0 &&
           static_cast<unsigned long long>(current.st_dev) == session.device &&
           static_cast<unsigned long long>(current.st_ino) == session.inode;
}
} // namespace zenny::gui
