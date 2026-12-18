#include "../recording_overlay.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

namespace zenny::core
{
namespace
{
constexpr UINT kMsgShow = WM_APP + 40;
constexpr UINT kMsgHide = WM_APP + 41;
constexpr UINT_PTR kTimerElapsed = 20;
constexpr wchar_t kBorderClass[] = L"ZennyRecordingBorderClass";
constexpr wchar_t kBarClass[] = L"ZennyRecordingBarClass";
constexpr DWORD kExcludeFromCapture = 0x00000011;

class Win32RecordingOverlay final : public RecordingOverlay
{
public:
    Win32RecordingOverlay()
    {
        std::promise<bool> ready;
        auto future = ready.get_future();
        m_thread = std::thread([this, ready = std::move(ready)]() mutable {
            runLoop(std::move(ready));
        });
        m_ready = future.get();
    }

    ~Win32RecordingOverlay() override
    {
        HWND border = nullptr;
        {
            std::lock_guard lock(m_mutex);
            border = m_borderHwnd;
        }
        if (border) {
            PostMessageW(border, WM_CLOSE, 0, 0);
        }
        if (m_thread.joinable()) {
            m_thread.join();
        }
    }

    void show(int x, int y, int width, int height, bool chinese,
              RecordingFormat, const ScreenRecordingOptions &,
              RecordingOverlayCallbacks callbacks) override
    {
        auto onStart = std::move(callbacks.onStart);
        HWND border = nullptr;
        {
            std::lock_guard lock(m_mutex);
            m_pendingShow = PendingShow{
                x, y, width, height, chinese, std::move(callbacks.onStop)};
            border = m_borderHwnd;
        }
        if (onStart) {
            onStart();
        }
        if (border) {
            PostMessageW(border, kMsgShow, 0, 0);
        }
    }

    void setState(RecordingOverlayState) override
    {
    }

    void hide() override
    {
        HWND border = nullptr;
        {
            std::lock_guard lock(m_mutex);
            border = m_borderHwnd;
        }
        if (border) {
            PostMessageW(border, kMsgHide, 0, 0);
        }
    }

private:
    struct PendingShow
    {
        int x = 0;
        int y = 0;
        int width = 0;
        int height = 0;
        bool chinese = true;
        std::function<void()> onStop;
    };

    static LRESULT CALLBACK borderProc(HWND hwnd, UINT msg, WPARAM wParam,
                                       LPARAM lParam)
    {
        if (msg == WM_NCCREATE) {
            const auto *cs = reinterpret_cast<const CREATESTRUCTW *>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        }
        auto *self = reinterpret_cast<Win32RecordingOverlay *>(
            GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) {
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
        return self->handleBorderMessage(hwnd, msg, wParam, lParam);
    }

    static LRESULT CALLBACK barProc(HWND hwnd, UINT msg, WPARAM wParam,
                                    LPARAM lParam)
    {
        if (msg == WM_NCCREATE) {
            const auto *cs = reinterpret_cast<const CREATESTRUCTW *>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        }
        auto *self = reinterpret_cast<Win32RecordingOverlay *>(
            GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) {
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
        return self->handleBarMessage(hwnd, msg, wParam, lParam);
    }

    void runLoop(std::promise<bool> ready)
    {
        HINSTANCE instance = GetModuleHandleW(nullptr);
        WNDCLASSEXW borderClass{};
        borderClass.cbSize = sizeof(borderClass);
        borderClass.style = CS_HREDRAW | CS_VREDRAW;
        borderClass.lpfnWndProc = &Win32RecordingOverlay::borderProc;
        borderClass.hInstance = instance;
        borderClass.hCursor =
            LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        borderClass.lpszClassName = kBorderClass;
        RegisterClassExW(&borderClass);

        WNDCLASSEXW barClass{};
        barClass.cbSize = sizeof(barClass);
        barClass.style = CS_HREDRAW | CS_VREDRAW;
        barClass.lpfnWndProc = &Win32RecordingOverlay::barProc;
        barClass.hInstance = instance;
        barClass.hCursor =
            LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        barClass.lpszClassName = kBarClass;
        RegisterClassExW(&barClass);

        HWND border =
            CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST |
                                WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                            kBorderClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr,
                            nullptr, instance, this);
        if (!border) {
            ready.set_value(false);
            return;
        }
        SetLayeredWindowAttributes(border, RGB(255, 0, 255), 0, LWA_COLORKEY);
        (void)SetWindowDisplayAffinity(border, kExcludeFromCapture);
        HWND bar = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kBarClass, L"",
            WS_POPUP, 0, 0, 1, 1, border, nullptr, instance, this);
        {
            std::lock_guard lock(m_mutex);
            m_borderHwnd = border;
            m_barHwnd = bar;
        }
        ready.set_value(bar != nullptr);
        if (!bar) {
            DestroyWindow(border);
            return;
        }

        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        {
            std::lock_guard lock(m_mutex);
            m_borderHwnd = nullptr;
            m_barHwnd = nullptr;
        }
    }

    LRESULT handleBorderMessage(HWND hwnd, UINT msg, WPARAM wParam,
                                LPARAM lParam)
    {
        switch (msg) {
        case kMsgShow: {
            PendingShow pending;
            {
                std::lock_guard lock(m_mutex);
                if (!m_pendingShow) {
                    return 0;
                }
                pending = std::move(*m_pendingShow);
                m_pendingShow.reset();
            }
            m_showing = true;
            m_chinese = pending.chinese;
            m_onStop = std::move(pending.onStop);
            m_stopHover = false;
            m_start = std::chrono::steady_clock::now();
            const int width = std::max(2, pending.width);
            const int height = std::max(2, pending.height);
            SetWindowPos(hwnd, HWND_TOPMOST, pending.x - 3, pending.y - 3,
                         width + 6, height + 6,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW);

            const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
            const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
            const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
            const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
            constexpr int barWidth = 196;
            constexpr int barHeight = 40;
            int barX = std::clamp(pending.x, vx, vx + vw - barWidth);
            int barY = pending.y - barHeight - 10;
            if (barY < vy) {
                barY = pending.y + height + 10;
            }
            barY = std::clamp(barY, vy, std::max(vy, vy + vh - barHeight));
            if (m_barHwnd) {
                SetWindowPos(m_barHwnd, HWND_TOPMOST, barX, barY, barWidth,
                             barHeight, SWP_NOACTIVATE | SWP_SHOWWINDOW);
                InvalidateRect(m_barHwnd, nullptr, FALSE);
            }
            SetTimer(hwnd, kTimerElapsed, 200, nullptr);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case kMsgHide:
            hideWindows(hwnd);
            return 0;
        case WM_TIMER:
            if (wParam == kTimerElapsed && m_barHwnd) {
                InvalidateRect(m_barHwnd, nullptr, FALSE);
            }
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rect{};
            GetClientRect(hwnd, &rect);
            HBRUSH background = CreateSolidBrush(RGB(255, 0, 255));
            FillRect(dc, &rect, background);
            DeleteObject(background);
            if (m_showing) {
                HBRUSH red = CreateSolidBrush(RGB(235, 45, 45));
                RECT top{0, 0, rect.right, 3};
                RECT bottom{0, rect.bottom - 3, rect.right, rect.bottom};
                RECT left{0, 0, 3, rect.bottom};
                RECT right{rect.right - 3, 0, rect.right, rect.bottom};
                FillRect(dc, &top, red);
                FillRect(dc, &bottom, red);
                FillRect(dc, &left, red);
                FillRect(dc, &right, red);
                DeleteObject(red);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CLOSE:
            hideWindows(hwnd);
            if (m_barHwnd) {
                DestroyWindow(m_barHwnd);
            }
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    void hideWindows(HWND border)
    {
        if (border) {
            KillTimer(border, kTimerElapsed);
            ShowWindow(border, SW_HIDE);
        }
        if (m_barHwnd) {
            ShowWindow(m_barHwnd, SW_HIDE);
        }
        m_showing = false;
        m_onStop = {};
        m_stopHover = false;
    }

    LRESULT handleBarMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rect{};
            GetClientRect(hwnd, &rect);
            HBRUSH background = CreateSolidBrush(RGB(30, 30, 34));
            FillRect(dc, &rect, background);
            DeleteObject(background);
            HBRUSH borderBrush = CreateSolidBrush(RGB(70, 70, 76));
            FrameRect(dc, &rect, borderBrush);
            DeleteObject(borderBrush);

            HBRUSH red = CreateSolidBrush(RGB(235, 55, 55));
            HGDIOBJ oldBrush = SelectObject(dc, red);
            HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
            Ellipse(dc, 12, 14, 24, 26);
            SelectObject(dc, oldPen);
            SelectObject(dc, oldBrush);
            DeleteObject(red);

            const auto elapsedMs =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - m_start)
                    .count();
            const long long totalSeconds =
                std::max<long long>(0, elapsedMs / 1000);
            wchar_t timeText[32]{};
            std::swprintf(timeText, 32, L"%02lld:%02lld", totalSeconds / 60,
                          totalSeconds % 60);
            HFONT font = CreateFontW(
                -15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
            HGDIOBJ oldFont = SelectObject(dc, font);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(240, 240, 240));
            RECT timeRect{32, 0, 112, rect.bottom};
            DrawTextW(dc, timeText, -1, &timeRect,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE);

            m_stopButton = RECT{118, 5, rect.right - 6, rect.bottom - 5};
            HBRUSH buttonBrush = CreateSolidBrush(
                m_stopHover ? RGB(255, 80, 80) : RGB(205, 45, 45));
            FillRect(dc, &m_stopButton, buttonBrush);
            DeleteObject(buttonBrush);
            SetTextColor(dc, RGB(255, 255, 255));
            const wchar_t *stopText = m_chinese ? L"停止" : L"Stop";
            DrawTextW(dc, stopText, -1, &m_stopButton,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, oldFont);
            DeleteObject(font);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_MOUSEMOVE: {
            const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            const bool hovered = PtInRect(&m_stopButton, point) != FALSE;
            if (hovered != m_stopHover) {
                m_stopHover = hovered;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (m_showing && PtInRect(&m_stopButton, point)) {
                auto callback = std::move(m_onStop);
                m_onStop = {};
                if (callback) {
                    callback();
                }
            }
            return 0;
        }
        case WM_SETCURSOR:
            SetCursor(LoadCursorW(
                nullptr,
                reinterpret_cast<LPCWSTR>(m_stopHover ? IDC_HAND : IDC_ARROW)));
            return TRUE;
        default:
            break;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    std::mutex m_mutex;
    HWND m_borderHwnd = nullptr;
    HWND m_barHwnd = nullptr;
    std::optional<PendingShow> m_pendingShow;
    bool m_ready = false;
    std::thread m_thread;

    bool m_showing = false;
    bool m_chinese = true;
    std::function<void()> m_onStop;
    std::chrono::steady_clock::time_point m_start;
    RECT m_stopButton{};
    bool m_stopHover = false;
};
} // namespace

std::unique_ptr<RecordingOverlay> createRecordingOverlay()
{
    return std::make_unique<Win32RecordingOverlay>();
}
} // namespace zenny::core
