#include "core/desktop_hotkey.h"

#include <cstdlib>
#include <iostream>

int main()
{
    if (!std::getenv("DISPLAY")) {
        return 77;
    }
    auto first = zenny::core::createDesktopHotkey();
    auto second = zenny::core::createDesktopHotkey();
    if (first->start("Ctrl+A+B", [] {})) {
        return 1;
    }
    const auto started = first->start("Ctrl+Alt+Shift+F8", [] {});
    if (!started) {
        std::cerr << started.error() << '\n';
        return 77;
    }
    if (second->start("Ctrl+Alt+Shift+F8", [] {})) {
        return 2;
    }
    first->stop();
    if (!second->start("Ctrl+Alt+Shift+F8", [] {})) {
        return 3;
    }
    second->stop();
    second->stop();
    return 0;
}
