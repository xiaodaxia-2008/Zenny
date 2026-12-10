#include "../system_tray.h"

#include <filesystem>
#include <future>
#include <mutex>
#include <string>
#include <thread>

// clang-format off
#include <windows.h>
#include <shellapi.h>
// clang-format on

namespace zenny::core
{
namespace
{
constexpr UINT kMsgTray = WM_APP + 10;
constexpr UINT kCmdOpenUi = 1001;
constexpr UINT kCmdExit = 1002;
constexpr UINT kCmdOpenDataDir = 1003;
constexpr wchar_t kTrayClassName[] = L"ZennyCliTrayWindowClass";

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

class Win32SystemTray final : public SystemTray
{
public:
    ~Win32SystemTray() override
    {
        stop();
    }

    bool start(const std::string &tooltip, const std::string &webUiUrl,
               TrayCallbacks callbacks) override
    {
        stop();
        m_tooltip = utf8ToWide(tooltip);
        m_webUiUrl = utf8ToWide(webUiUrl);
        m_callbacks = std::move(callbacks);

        std::promise<bool> ready;
        auto readyFuture = ready.get_future();
        m_thread = std::thread([this, ready = std::move(ready)]() mutable {
            runLoop(std::move(ready));
        });
        const bool ok = readyFuture.get();
        if (!ok && m_thread.joinable()) {
            m_thread.join();
        }
        return ok;
    }

    void stop() override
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
        auto *self = reinterpret_cast<Win32SystemTray *>(
            GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) {
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
        return self->handleMessage(hwnd, msg, wParam, lParam);
    }

    void openWebUi() const
    {
        if (!m_webUiUrl.empty()) {
            ShellExecuteW(nullptr, L"open", m_webUiUrl.c_str(), nullptr,
                          nullptr, SW_SHOWNORMAL);
        }
    }

    void openDataDir() const
    {
        if (!m_callbacks.dataDir.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(m_callbacks.dataDir, ec);
            ShellExecuteW(nullptr, L"open",
                          m_callbacks.dataDir.wstring().c_str(), nullptr,
                          nullptr, SW_SHOWNORMAL);
        }
    }

    void addTrayIcon(HWND hwnd)
    {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = 1;
        nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        nid.uCallbackMessage = kMsgTray;
        nid.hIcon = m_icon;
        wcsncpy_s(nid.szTip, m_tooltip.c_str(), _TRUNCATE);
        Shell_NotifyIconW(NIM_ADD, &nid);
    }

    void removeTrayIcon(HWND hwnd)
    {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &nid);
    }

    void showContextMenu(HWND hwnd)
    {
        HMENU menu = CreatePopupMenu();
        if (!menu) {
            return;
        }
        AppendMenuW(menu, MF_STRING, kCmdOpenUi, L"打开网页配置");
        if (!m_callbacks.dataDir.empty()) {
            AppendMenuW(menu, MF_STRING, kCmdOpenDataDir, L"打开数据目录");
        }
        SetMenuDefaultItem(menu, kCmdOpenUi, FALSE);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kCmdExit, L"退出");

        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(hwnd);
        TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0,
                       hwnd, nullptr);
        PostMessageW(hwnd, WM_NULL, 0, 0);
        DestroyMenu(menu);
    }

    void runLoop(std::promise<bool> ready)
    {
        HINSTANCE instance = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &Win32SystemTray::windowProc;
        wc.hInstance = instance;
        wc.lpszClassName = kTrayClassName;
        RegisterClassExW(&wc);

        m_taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");
        m_icon = LoadIconW(instance, L"IDI_ICON1");
        if (!m_icon) {
            m_icon =
                LoadIconW(nullptr, reinterpret_cast<LPCWSTR>(IDI_APPLICATION));
        }

        HWND hwnd =
            CreateWindowExW(0, kTrayClassName, L"ZennyCLI Tray", WS_POPUP, 0, 0,
                            0, 0, nullptr, nullptr, instance, this);
        {
            std::lock_guard lock(m_mutex);
            m_hwnd = hwnd;
        }
        if (!hwnd) {
            ready.set_value(false);
            return;
        }

        addTrayIcon(hwnd);
        ready.set_value(true);
        if (!m_callbacks.startUrl.empty()) {
            const auto initialUrl = utf8ToWide(m_callbacks.startUrl);
            ShellExecuteW(nullptr, L"open", initialUrl.c_str(), nullptr,
                          nullptr, SW_SHOWNORMAL);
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

    LRESULT handleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        if (m_taskbarCreatedMsg && msg == m_taskbarCreatedMsg) {
            addTrayIcon(hwnd);
            return 0;
        }
        switch (msg) {
        case kMsgTray:
            switch (LOWORD(lParam)) {
            case WM_LBUTTONUP:
                openWebUi();
                return 0;
            case WM_RBUTTONUP:
            case WM_CONTEXTMENU:
                showContextMenu(hwnd);
                return 0;
            default:
                break;
            }
            return 0;
        case WM_COMMAND:
            switch (LOWORD(wParam)) {
            case kCmdOpenUi:
                openWebUi();
                return 0;
            case kCmdOpenDataDir:
                openDataDir();
                return 0;
            case kCmdExit:
                if (m_callbacks.onExit) {
                    m_callbacks.onExit();
                }
                return 0;
            default:
                break;
            }
            return 0;
        case WM_CLOSE:
            removeTrayIcon(hwnd);
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
    }

    std::mutex m_mutex;
    HWND m_hwnd = nullptr;
    HICON m_icon = nullptr;
    UINT m_taskbarCreatedMsg = 0;
    std::wstring m_tooltip;
    std::wstring m_webUiUrl;
    TrayCallbacks m_callbacks;
    std::thread m_thread;
};
} // namespace

std::unique_ptr<SystemTray> createSystemTray()
{
    return std::make_unique<Win32SystemTray>();
}
} // namespace zenny::core
