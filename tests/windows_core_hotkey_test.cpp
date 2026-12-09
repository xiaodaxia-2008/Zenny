#include "core/desktop_hotkey.h"

#include <string>

int main()
{
    auto hotkey = zenny::core::createDesktopHotkey();
    if (!hotkey) {
        return 1;
    }
    if (!hotkey->start("LeftCtrl", [] {})) {
        return 77;
    }
    hotkey->stop();
    hotkey->stop();
    if (!hotkey->start("RightShift", [] {})) {
        return 1;
    }
    hotkey->stop();
    const auto invalid = hotkey->start("not-a-hotkey", [] {});
    if (invalid || invalid.error().empty()) {
        return 1;
    }
    if (hotkey->start("Ctrl+A+B", [] {}) || hotkey->start("Ctrl+F25", [] {}) ||
        hotkey->start("Ctrl+A+", [] {}))
    {
        return 1;
    }
    if (!hotkey->start("Ctrl+Alt+Shift+F24", [] {})) {
        return 77;
    }
    hotkey->stop();
    return 0;
}
