#pragma once
#include <cstdint>

namespace zenny::core
{
// Mark a native socket handle so it is not inherited by child processes.
void setCloseOnExec(std::intptr_t socket);
} // namespace zenny::core
