#include "../voice_overlay.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace zenny::core
{
namespace
{
constexpr UINT kMsgUpdate = WM_APP + 1;
constexpr UINT kMsgHideAfter = WM_APP + 2;
constexpr UINT kMsgHide = WM_APP + 3;
constexpr UINT_PTR kTimerBlink = 1;
constexpr UINT_PTR kTimerHide = 2;
constexpr UINT kBlinkIntervalMs = 50;
constexpr int kBaseWidth = 340;
constexpr int kBaseHeight = 64;
constexpr int kBaseRadius = 14;
constexpr int kBaseBottomMargin = 32;
constexpr wchar_t kClassName[] = L"ZennyNativeVoiceOverlayClass";

std::wstring utf8ToWide(const std::string &text)
{
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) {
        return {};
    }
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        result.data(), size);
    return result;
}

int scaleForDpi(int value, UINT dpi)
{
    return MulDiv(value, static_cast<int>(dpi), 96);
}

class Win32VoiceOverlay final : public VoiceOverlay
{
public:
    Win32VoiceOverlay()
    {
        std::promise<void> ready;
        auto readyFuture = ready.get_future();
        m_thread = std::thread([this, ready = std::move(ready)]() mutable {
            runLoop(std::move(ready));
        });
        readyFuture.wait();
    }

    ~Win32VoiceOverlay() override
    {
        HWND hwnd = nullptr;
        {
            std::lock_guard lock(m_mutex);
            hwnd = m_hwnd;
        }
        if (hwnd) {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        }
        if (m_thread.joinable()) {
            m_thread.join();
        }
    }

    void show(const OverlayContent &content) override
    {
        HWND hwnd = nullptr;
        {
            std::lock_guard lock(m_mutex);
            m_pendingContent = content;
            hwnd = m_hwnd;
        }
        if (hwnd) {
            PostMessageW(hwnd, kMsgUpdate, 0, 0);
        }
    }

    void hideAfter(int milliseconds) override
    {
        HWND hwnd = nullptr;
        {
            std::lock_guard lock(m_mutex);
            hwnd = m_hwnd;
        }
        if (hwnd) {
            PostMessageW(hwnd, kMsgHideAfter,
                         static_cast<WPARAM>(std::max(0, milliseconds)), 0);
        }
    }

    void hide() override
    {
        HWND hwnd = nullptr;
        {
            std::lock_guard lock(m_mutex);
            hwnd = m_hwnd;
        }
        if (hwnd) {
            PostMessageW(hwnd, kMsgHide, 0, 0);
        }
    }

private:
    static LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wParam,
                                       LPARAM lParam)
    {
        if (msg == WM_NCCREATE) {
            const auto *cs = reinterpret_cast<const CREATESTRUCTW *>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
        auto *self = reinterpret_cast<Win32VoiceOverlay *>(
            GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) {
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
        return self->handleMessage(hwnd, msg, wParam, lParam);
    }

    void runLoop(std::promise<void> ready)
    {
        HINSTANCE instance = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &Win32VoiceOverlay::windowProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        wc.lpszClassName = kClassName;
        RegisterClassExW(&wc);

        HWND hwnd = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            kClassName, L"ZenVox Overlay", WS_POPUP, 0, 0, kBaseWidth,
            kBaseHeight, nullptr, nullptr, instance, this);
        {
            std::lock_guard lock(m_mutex);
            m_hwnd = hwnd;
        }
        ready.set_value();

        if (!hwnd) {
            return;
        }

        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        {
            std::lock_guard lock(m_mutex);
            m_hwnd = nullptr;
        }
    }

    void positionAndResize(HWND hwnd)
    {
        POINT cursor{};
        GetCursorPos(&cursor);
        HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        RECT workArea{0, 0, GetSystemMetrics(SM_CXSCREEN),
                      GetSystemMetrics(SM_CYSCREEN)};
        if (GetMonitorInfoW(monitor, &info)) {
            workArea = info.rcWork;
        }
        // Move to the target monitor before querying DPI so GetDpiForWindow
        // reflects the destination display rather than the previous one.
        SetWindowPos(hwnd, HWND_TOPMOST, workArea.left, workArea.top, 0, 0,
                     SWP_NOSIZE | SWP_NOACTIVATE);
        const UINT dpi = GetDpiForWindow(hwnd);
        m_dpi = dpi ? dpi : 96;
        const int width = scaleForDpi(kBaseWidth, m_dpi);
        const int height = scaleForDpi(kBaseHeight, m_dpi);
        const int margin = scaleForDpi(kBaseBottomMargin, m_dpi);
        const int radius = scaleForDpi(kBaseRadius, m_dpi);

        int x = workArea.left + ((workArea.right - workArea.left) - width) / 2;
        if (x < workArea.left + 8) {
            x = workArea.left + 8;
        }
        const int y =
            std::max<int>(workArea.top + 8, workArea.bottom - height - margin);

        SetWindowPos(hwnd, HWND_TOPMOST, x, y, width, height,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        HRGN region =
            CreateRoundRectRgn(0, 0, width + 1, height + 1, radius, radius);
        SetWindowRgn(hwnd, region, TRUE);
    }

    LRESULT handleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_ERASEBKGND:
            return 1;
        case kMsgUpdate: {
            KillTimer(hwnd, kTimerHide);
            {
                std::lock_guard lock(m_mutex);
                m_content = m_pendingContent;
            }
            const double clampedOpacity =
                std::clamp(m_content.opacity, 0.15, 1.0);
            SetLayeredWindowAttributes(
                hwnd, 0, static_cast<BYTE>(clampedOpacity * 255.0), LWA_ALPHA);
            if (m_content.busy) {
                if (!m_blinkActive) {
                    m_blinkActive = true;
                    m_blinkTick = 0;
                    SetTimer(hwnd, kTimerBlink, kBlinkIntervalMs, nullptr);
                }
            }
            else {
                m_blinkActive = false;
                KillTimer(hwnd, kTimerBlink);
            }
            if (!IsWindowVisible(hwnd)) {
                positionAndResize(hwnd);
                ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case kMsgHideAfter: {
            const UINT delay = static_cast<UINT>(wParam);
            KillTimer(hwnd, kTimerHide);
            if (delay == 0) {
                m_blinkActive = false;
                KillTimer(hwnd, kTimerBlink);
                ShowWindow(hwnd, SW_HIDE);
            }
            else {
                SetTimer(hwnd, kTimerHide, delay, nullptr);
            }
            return 0;
        }
        case kMsgHide:
            KillTimer(hwnd, kTimerHide);
            KillTimer(hwnd, kTimerBlink);
            m_blinkActive = false;
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        case WM_TIMER:
            if (wParam == kTimerBlink) {
                ++m_blinkTick;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            else if (wParam == kTimerHide) {
                KillTimer(hwnd, kTimerHide);
                KillTimer(hwnd, kTimerBlink);
                m_blinkActive = false;
                ShowWindow(hwnd, SW_HIDE);
            }
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            paint(hwnd, hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CLOSE:
            KillTimer(hwnd, kTimerHide);
            KillTimer(hwnd, kTimerBlink);
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
    }

    void paint(HWND hwnd, HDC hdc)
    {
        RECT rect{};
        GetClientRect(hwnd, &rect);
        const int width = rect.right - rect.left;
        const int height = rect.bottom - rect.top;
        if (width <= 0 || height <= 0) {
            return;
        }

        HDC memDc = CreateCompatibleDC(hdc);
        HBITMAP memBmp = CreateCompatibleBitmap(hdc, width, height);
        HGDIOBJ oldBmp = SelectObject(memDc, memBmp);

        HBRUSH bgBrush = CreateSolidBrush(RGB(45, 45, 48));
        FillRect(memDc, &rect, bgBrush);
        DeleteObject(bgBrush);

        const int radius = scaleForDpi(kBaseRadius, m_dpi);
        HPEN borderPen = CreatePen(PS_SOLID, 1, RGB(82, 82, 88));
        HGDIOBJ oldPen = SelectObject(memDc, borderPen);
        HGDIOBJ oldBrush = SelectObject(memDc, GetStockObject(NULL_BRUSH));
        RoundRect(memDc, 0, 0, width, height, radius, radius);
        SelectObject(memDc, oldBrush);
        SelectObject(memDc, oldPen);
        DeleteObject(borderPen);

        SetBkMode(memDc, TRANSPARENT);

        const int padX = scaleForDpi(14, m_dpi);
        const int maxTitleWidth = scaleForDpi(74, m_dpi);
        const int dotSize = scaleForDpi(8, m_dpi);

        // Pulse indicator dot while busy.
        double pulse = 1.0;
        if (m_content.busy) {
            const double phase =
                static_cast<double>(m_blinkTick % 24) / 24.0 * 6.283185307;
            pulse = 0.25 + 0.75 * (0.5 - 0.5 * std::cos(phase));
        }
        const int dotR =
            m_content.busy ? static_cast<int>(90 + 150 * pulse) : 96;
        const int dotG =
            m_content.busy ? static_cast<int>(180 + 60 * pulse) : 200;
        const int dotB =
            m_content.busy ? static_cast<int>(120 + 135 * pulse) : 140;
        HBRUSH dotBrush = CreateSolidBrush(RGB(dotR, dotG, dotB));
        HPEN dotPen = CreatePen(PS_SOLID, 1, RGB(dotR, dotG, dotB));
        oldBrush = SelectObject(memDc, dotBrush);
        oldPen = SelectObject(memDc, dotPen);
        const int dotY = (height - dotSize) / 2;
        Ellipse(memDc, padX, dotY, padX + dotSize, dotY + dotSize);
        SelectObject(memDc, oldBrush);
        SelectObject(memDc, oldPen);
        DeleteObject(dotBrush);
        DeleteObject(dotPen);

        const int titleLeft = padX + dotSize + scaleForDpi(8, m_dpi);
        const std::wstring title = utf8ToWide(m_content.title);
        int titleWidth = 0;
        if (!title.empty()) {
            HFONT titleFont =
                CreateFontW(-scaleForDpi(18, m_dpi), 0, 0, 0, FW_NORMAL, FALSE,
                            FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI Emoji");
            HGDIOBJ oldFont = SelectObject(memDc, titleFont);
            RECT calcRect{0, 0, maxTitleWidth, height};
            DrawTextW(memDc, title.c_str(), static_cast<int>(title.size()),
                      &calcRect, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
            titleWidth =
                std::min(maxTitleWidth,
                         static_cast<int>(calcRect.right - calcRect.left) +
                             scaleForDpi(8, m_dpi));
            const int titleAlpha =
                m_content.busy ? static_cast<int>(110 + 130 * pulse) : 230;
            SetTextColor(memDc, RGB(titleAlpha, titleAlpha, titleAlpha));
            RECT titleRect{titleLeft, 0, titleLeft + titleWidth, height};
            DrawTextW(memDc, title.c_str(), static_cast<int>(title.size()),
                      &titleRect,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(memDc, oldFont);
            DeleteObject(titleFont);
        }

        const int detailLeft = titleLeft + titleWidth;
        const std::wstring detail = utf8ToWide(m_content.detail);
        HFONT detailFont = CreateFontW(
            -scaleForDpi(14, m_dpi), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        HGDIOBJ oldFont = SelectObject(memDc, detailFont);
        SetTextColor(memDc, RGB(232, 232, 236));
        RECT detailRect{detailLeft, 0, width - padX, height};
        SIZE textSize{};
        GetTextExtentPoint32W(memDc, detail.c_str(),
                              static_cast<int>(detail.size()), &textSize);
        const UINT align = textSize.cx > (detailRect.right - detailRect.left)
                               ? DT_RIGHT
                               : DT_LEFT;
        DrawTextW(memDc, detail.c_str(), static_cast<int>(detail.size()),
                  &detailRect,
                  align | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(memDc, oldFont);
        DeleteObject(detailFont);

        BitBlt(hdc, 0, 0, width, height, memDc, 0, 0, SRCCOPY);
        SelectObject(memDc, oldBmp);
        DeleteObject(memBmp);
        DeleteDC(memDc);
    }

    std::mutex m_mutex;
    HWND m_hwnd = nullptr;
    OverlayContent m_pendingContent;
    OverlayContent m_content;
    UINT m_dpi = 96;
    bool m_blinkActive = false;
    unsigned int m_blinkTick = 0;
    std::thread m_thread;
};
} // namespace

std::unique_ptr<VoiceOverlay> createVoiceOverlay()
{
    return std::make_unique<Win32VoiceOverlay>();
}
} // namespace zenny::core
