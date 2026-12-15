#include "../window_activation.h"

#include <windows.h>

namespace zenny::gui
{
void activateWindow(Rid window, std::string_view)
{
    Rwindow_show(window);
    Rwindow_focus(window);
}

void allowActivationForwarding()
{
    AllowSetForegroundWindow(ASFW_ANY);
}
} // namespace zenny::gui
