#pragma once

#include <Raven.h>

#include <string_view>

namespace zenny::gui
{
void activateWindow(Rid window, std::string_view token);

// Lets the instance that is already running take the foreground: called by
// the one that leaves, where the system would otherwise refuse it (Windows).
void allowActivationForwarding();
} // namespace zenny::gui
