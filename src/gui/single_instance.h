#pragma once

#include <cstdint>
#include <string>

namespace zenny::gui
{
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

    bool takeActivation(std::string &token);
    bool sessionAlive() const;
    SingleInstance(const SingleInstance &) = delete;
    SingleInstance &operator=(const SingleInstance &) = delete;

private:
    int m_socket = -1;
    State m_state = State::Error;
    std::string m_sessionSocketPath;
    uint64_t m_sessionSocketDevice = 0;
    uint64_t m_sessionSocketInode = 0;
};
} // namespace zenny::gui
