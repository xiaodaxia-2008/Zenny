#pragma once

#include "../desktop_hotkey.h"

namespace zenny::core
{
std::unique_ptr<DesktopHotkey> createX11Hotkey();
std::unique_ptr<DesktopHotkey> createPortalHotkey();
std::unique_ptr<DesktopHotkey> createKdePortalHotkey();
std::string portalShortcutId(const std::string &shortcut);
} // namespace zenny::core
