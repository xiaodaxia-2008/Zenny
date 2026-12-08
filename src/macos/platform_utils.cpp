#include "../platform_utils.h"

namespace zenny
{

void configureNonActivatingOverlay(WId)
{
}

void pasteTextToActiveWindow(const QString &, bool, bool, bool)
{
}

SelectedTextSnapshot readSelectedText()
{
    return {};
}

bool replaceSelectedText(const SelectedTextSnapshot &, const QString &, bool,
                         bool, bool)
{
    return false;
}

SysWindowInfo nativeWindowInfoAtCursor()
{
    return {};
}

} // namespace zenny
