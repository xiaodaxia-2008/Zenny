#pragma once

#include <Raven.h>

namespace zenny::gui
{
void configureAppIdentity();
void setAppWindowIcon(Rid window);
void setNativeWindowIcon(Rid window, const unsigned char *pixels, int width,
                         int height);
void configureMainWindowShape(Rid window);
// The dark (1) or light (0) mode of the system, -1 when the platform does not
// report it.
int systemPrefersDark();
} // namespace zenny::gui
