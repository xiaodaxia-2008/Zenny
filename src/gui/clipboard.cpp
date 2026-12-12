#include "clipboard.h"

#include <Raven.h>

#include <string>

namespace zenny::gui
{
void setClipboardText(std::string_view text)
{
    const std::string terminated(text);
    Rclipboard_set_text(terminated.c_str());
    setClipboardTextPlatformFallback(terminated);
}
} // namespace zenny::gui
