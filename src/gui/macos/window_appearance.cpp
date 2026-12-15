#include "../window_appearance.h"

namespace zenny::gui
{
void configureAppIdentity()
{
}

void setNativeWindowIcon(Rid, const unsigned char *, int, int)
{
}

void configureMainWindowShape(Rid)
{
}

int systemPrefersDark()
{
    // Not read yet: the appearance comes from Cocoa, which this file does not
    // use.
    return -1;
}
} // namespace zenny::gui
