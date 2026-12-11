#include "../single_instance.h"

namespace zenny::gui
{
SingleInstance::SingleInstance() : m_state(State::Primary)
{
}

SingleInstance::~SingleInstance() = default;

bool SingleInstance::takeActivation()
{
    return false;
}
} // namespace zenny::gui
