#include "../single_instance.h"

namespace zenny::gui
{
SingleInstance::SingleInstance() : m_state(State::Primary)
{
}

SingleInstance::~SingleInstance() = default;

bool SingleInstance::takeActivation(std::string &token)
{
    token.clear();
    return false;
}

bool SingleInstance::sessionAlive() const
{
    return true;
}
} // namespace zenny::gui
