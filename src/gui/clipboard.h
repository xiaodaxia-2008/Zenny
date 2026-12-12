#pragma once

#include <string_view>

namespace zenny::gui
{
// Must be called on the Raven UI thread.
void setClipboardText(std::string_view text);
void setClipboardTextPlatformFallback(std::string_view text);
} // namespace zenny::gui
