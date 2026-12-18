#pragma once

#include "screenshot.h"

#include <atomic>
#include <cstdint>
#include <vector>

namespace zenny::core
{
// A visible top-level window that screenshot smart selection can snap to.
struct SnapWindow
{
    std::uintptr_t handle = 0;
    // Absolute virtual-screen physical pixels, clipped to the desktop.
    ScreenRect bounds;
    // Bounding boxes of visible UI Automation descendants (same coordinates).
    std::vector<ScreenRect> elements;
};

// Enumerates visible external top-level windows in Z order (topmost first),
// skipping the window with `excludeWindow` (the screenshot overlay itself) and
// windows that are not useful capture targets.
std::vector<SnapWindow> enumerateSnapWindows(std::uintptr_t excludeWindow);

// Collects the visible descendant element rectangles of `windows` on a worker
// thread. Results are aligned with `windows`; cancelling stops early.
std::vector<std::vector<ScreenRect>>
collectSnapElements(const std::vector<SnapWindow> &windows,
                    const std::atomic_bool &cancel);
} // namespace zenny::core
