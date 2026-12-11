#pragma once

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

    bool takeActivation();
    SingleInstance(const SingleInstance &) = delete;
    SingleInstance &operator=(const SingleInstance &) = delete;

private:
    int m_socket = -1;
    State m_state = State::Error;
};
} // namespace zenny::gui
