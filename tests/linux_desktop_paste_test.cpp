#include "core/desktop_paste.h"
#include <cstdlib>

int main()
{
    unsetenv("DISPLAY");
    const auto result = zenny::core::sendPasteShortcut();
    return !result && !result.error().empty() ? 0 : 1;
}
