#include "core/voice_overlay.h"

#include <chrono>
#include <iostream>
#include <thread>
#include <windows.h>

int main()
{
    auto overlay = zenny::core::createVoiceOverlay();
    if (!overlay) {
        std::cerr << "createVoiceOverlay returned null\n";
        return 1;
    }

    HWND foregroundBefore = GetForegroundWindow();

    overlay->show({"🎙", "Recording...", true, 0.85});
    HWND overlayHwnd = nullptr;
    for (int i = 0; i < 40; ++i) {
        overlayHwnd = FindWindowW(L"ZennyNativeVoiceOverlayClass", nullptr);
        if (overlayHwnd && IsWindowVisible(overlayHwnd)) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    if (!overlayHwnd || !IsWindowVisible(overlayHwnd)) {
        std::cerr << "overlay window did not become visible\n";
        return 1;
    }
    if (GetForegroundWindow() != foregroundBefore) {
        std::cerr << "overlay stole foreground focus\n";
        return 1;
    }

    overlay->show({"✨", "Selected text revised", false, 0.85});
    overlay->hideAfter(60);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    if (IsWindowVisible(overlayHwnd)) {
        std::cerr << "overlay did not hide after delay\n";
        return 1;
    }

    overlay->show({"🎙", "Recording...", true, 0.85});
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    overlay->hide();
    for (int i = 0; i < 20 && IsWindowVisible(overlayHwnd); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    if (IsWindowVisible(overlayHwnd)) {
        std::cerr << "overlay did not hide on hide()\n";
        return 1;
    }

    return 0;
}
