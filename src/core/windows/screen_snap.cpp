#include "../screen_snap.h"

#include <UIAutomation.h>
#include <dwmapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <string>
#include <utility>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace zenny::core
{
namespace
{
using Microsoft::WRL::ComPtr;

constexpr std::size_t kMaxUiaWindows = 8;
constexpr std::size_t kMaxElementsPerWindow = 800;
constexpr std::size_t kMaxTotalElements = 2000;
constexpr int kMaxUiaDepth = 16;
constexpr auto kMaxUiaBudget = std::chrono::milliseconds(550);

ScreenRect intersectRect(const RECT &rect, const ScreenRect &bounds)
{
    const int left = std::max<int>(rect.left, bounds.x);
    const int top = std::max<int>(rect.top, bounds.y);
    const int right = std::min<int>(rect.right, bounds.x + bounds.width);
    const int bottom = std::min<int>(rect.bottom, bounds.y + bounds.height);
    const int width = right - left;
    const int height = bottom - top;
    if (width <= 0 || height <= 0) {
        return {};
    }
    return ScreenRect{left, top, width, height};
}

bool sameRect(const ScreenRect &a, const ScreenRect &b)
{
    return a.x == b.x && a.y == b.y && a.width == b.width &&
           a.height == b.height;
}

struct EnumState
{
    std::uintptr_t excludeWindow = 0;
    ScreenRect virtualBounds;
    std::vector<SnapWindow> windows;
};

std::wstring windowClass(HWND hwnd)
{
    wchar_t buffer[128]{};
    const int length = GetClassNameW(hwnd, buffer, 128);
    if (length <= 0) {
        return {};
    }
    return std::wstring(buffer, static_cast<std::size_t>(length));
}

BOOL CALLBACK enumWindowProc(HWND hwnd, LPARAM lparam)
{
    auto *state = reinterpret_cast<EnumState *>(lparam);
    if (!state ||
        reinterpret_cast<std::uintptr_t>(hwnd) == state->excludeWindow)
    {
        return TRUE;
    }
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        return TRUE;
    }
    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & (WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT)) != 0) {
        return TRUE;
    }
    if ((exStyle & WS_EX_LAYERED) != 0) {
        BYTE alpha = 255;
        DWORD flags = 0;
        if (GetLayeredWindowAttributes(hwnd, nullptr, &alpha, &flags) &&
            (flags & LWA_ALPHA) != 0 && alpha == 0)
        {
            return TRUE;
        }
    }
    const DWORD cloaked = 0;
    DWORD cloakedValue = cloaked;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloakedValue,
                                        sizeof(cloakedValue))) &&
        cloakedValue != 0)
    {
        return TRUE;
    }
    const std::wstring className = windowClass(hwnd);
    if (className == L"Progman" || className == L"WorkerW" ||
        className == L"Shell_TrayWnd" ||
        className == L"Shell_SecondaryTrayWnd" ||
        className == L"Windows.UI.Core.CoreWindow")
    {
        return TRUE;
    }

    RECT rect{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rect,
                                     sizeof(rect))) &&
        !GetWindowRect(hwnd, &rect))
    {
        return TRUE;
    }
    const ScreenRect bounds = intersectRect(rect, state->virtualBounds);
    if (bounds.width < 16 || bounds.height < 16) {
        return TRUE;
    }
    SnapWindow window;
    window.handle = reinterpret_cast<std::uintptr_t>(hwnd);
    window.bounds = bounds;
    state->windows.push_back(std::move(window));
    return TRUE;
}

bool comInit()
{
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    return hr == S_OK || hr == S_FALSE;
}

void collectWindowElements(IUIAutomationTreeWalker *walker,
                           IUIAutomationElement *root,
                           const ScreenRect &windowBounds,
                           std::vector<ScreenRect> &out, std::size_t budget,
                           std::chrono::steady_clock::time_point deadline,
                           const std::atomic_bool &cancel)
{
    struct QueueItem
    {
        ComPtr<IUIAutomationElement> element;
        ScreenRect parentRect;
        int depth = 0;
    };

    std::deque<QueueItem> queue;
    queue.push_back({ComPtr<IUIAutomationElement>(root), windowBounds, 0});
    const ScreenRect zeroRect{};
    while (!queue.empty()) {
        if (cancel.load(std::memory_order_relaxed) ||
            std::chrono::steady_clock::now() >= deadline ||
            out.size() >= budget)
        {
            break;
        }
        QueueItem item = std::move(queue.front());
        queue.pop_front();
        if (item.depth >= kMaxUiaDepth) {
            continue;
        }
        ComPtr<IUIAutomationElement> child;
        if (FAILED(walker->GetFirstChildElement(item.element.Get(), &child)) ||
            !child)
        {
            continue;
        }
        while (child) {
            if (cancel.load(std::memory_order_relaxed) ||
                std::chrono::steady_clock::now() >= deadline ||
                out.size() >= budget)
            {
                break;
            }
            ComPtr<IUIAutomationElement> next;
            walker->GetNextSiblingElement(child.Get(), &next);

            BOOL offscreen = FALSE;
            const bool isOffscreen =
                SUCCEEDED(child->get_CurrentIsOffscreen(&offscreen)) &&
                offscreen != FALSE;
            if (!isOffscreen) {
                ScreenRect childRect = item.parentRect;
                bool shouldDescend = true;
                RECT raw{};
                if (SUCCEEDED(child->get_CurrentBoundingRectangle(&raw))) {
                    const ScreenRect rect = intersectRect(raw, windowBounds);
                    if (rect.width >= 12 && rect.height >= 12) {
                        childRect = rect;
                        if (!sameRect(rect, windowBounds) &&
                            !sameRect(rect, item.parentRect))
                        {
                            bool duplicate = false;
                            for (const auto &existing : out) {
                                if (sameRect(existing, rect)) {
                                    duplicate = true;
                                    break;
                                }
                            }
                            if (!duplicate) {
                                out.push_back(rect);
                            }
                        }
                        shouldDescend = rect.width >= 32 && rect.height >= 32;
                    }
                }
                if (shouldDescend) {
                    queue.push_back(
                        {std::move(child), childRect, item.depth + 1});
                }
            }
            child = std::move(next);
        }
    }
}
} // namespace

std::vector<SnapWindow> enumerateSnapWindows(std::uintptr_t excludeWindow)
{
    EnumState state;
    state.excludeWindow = excludeWindow;
    state.virtualBounds = virtualScreenBounds();
    if (state.virtualBounds.width <= 0 || state.virtualBounds.height <= 0) {
        return {};
    }
    EnumWindows(&enumWindowProc, reinterpret_cast<LPARAM>(&state));
    return state.windows;
}

std::vector<std::vector<ScreenRect>>
collectSnapElements(const std::vector<SnapWindow> &windows,
                    const std::atomic_bool &cancel)
{
    std::vector<std::vector<ScreenRect>> results(windows.size());
    if (windows.empty() || cancel.load(std::memory_order_relaxed)) {
        return results;
    }
    const bool initialized = comInit();

    struct ComScope
    {
        bool initialized = false;

        ~ComScope()
        {
            if (initialized) {
                CoUninitialize();
            }
        }
    } comScope{initialized};

    (void)comScope.initialized;

    ComPtr<IUIAutomation> automation;
    if (FAILED(CoCreateInstance(
            CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
            IID_IUIAutomation,
            reinterpret_cast<void **>(automation.GetAddressOf()))) ||
        !automation)
    {
        return results;
    }
    ComPtr<IUIAutomationTreeWalker> walker;
    if (FAILED(automation->get_ControlViewWalker(&walker)) || !walker) {
        return results;
    }
    const auto deadline = std::chrono::steady_clock::now() + kMaxUiaBudget;
    std::size_t totalCollected = 0;
    for (std::size_t index = 0;
         index < windows.size() && index < kMaxUiaWindows; ++index)
    {
        if (cancel.load(std::memory_order_relaxed) ||
            std::chrono::steady_clock::now() >= deadline ||
            totalCollected >= kMaxTotalElements)
        {
            break;
        }
        const auto &win = windows[index];
        if (!win.handle) {
            continue;
        }
        ComPtr<IUIAutomationElement> root;
        if (FAILED(automation->ElementFromHandle(
                reinterpret_cast<HWND>(win.handle), &root)) ||
            !root)
        {
            continue;
        }
        const std::size_t remaining = kMaxTotalElements - totalCollected;
        const std::size_t budget = (std::min)(remaining, kMaxElementsPerWindow);
        collectWindowElements(walker.Get(), root.Get(), win.bounds,
                              results[index], budget, deadline, cancel);
        totalCollected += results[index].size();
    }
    return results;
}
} // namespace zenny::core
