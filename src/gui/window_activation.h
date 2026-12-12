#pragma once

#include <Raven.h>

#include <string_view>

namespace zenny::gui
{
void activateWindow(Rid window, std::string_view token);
}
