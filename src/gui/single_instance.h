#pragma once

#include <memory>
#include <string>

namespace zenny::gui
{
/*
 * One Zenny per user and desktop session. The first instance listens on a
 * local socket (portable, Boost.Asio); a later one connects to it, hands over
 * the activation token and leaves. Implemented once in single_instance.cpp.
 */
class SingleInstance
{
public:
    enum class State
    {
        Primary,
        Existing,
        Error
    };
    SingleInstance();
    ~SingleInstance();

    State state() const
    {
        return m_state;
    }

    // Takes the activation request waiting on the socket, if any: the token
    // the window system gave the second instance (empty when it gave none).
    bool takeActivation(std::string &token);

    // The desktop session this process runs in is still there. Defined by
    // each platform: Windows and macOS always say yes, Wayland watches the
    // session socket of the compositor.
    bool sessionAlive() const;

    SingleInstance(const SingleInstance &) = delete;
    SingleInstance &operator=(const SingleInstance &) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    State m_state = State::Error;
};
} // namespace zenny::gui
