#pragma once

#include <Raven.h>

namespace zenny::gui
{
void configureAppIdentity();
void setAppWindowIcon(Rid window);
void setNativeWindowIcon(Rid window, const unsigned char *pixels, int width,
                         int height);
void configureMainWindowShape(Rid window);
} // namespace zenny::gui
