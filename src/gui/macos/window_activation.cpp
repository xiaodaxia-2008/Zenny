#include "../window_activation.h"

namespace zenny::gui
{
void activateWindow(Rid window, std::string_view)
{
    Rwindow_show(window);
    Rwindow_focus(window);
}

void allowActivationForwarding()
{
}
} // namespace zenny::gui
