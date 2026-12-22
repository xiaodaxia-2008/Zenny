#include "../screen_capture.h"
#include <UIAutomation.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <memory>
#include <oleauto.h>
#include <type_traits>
#include <unordered_set>
#include <windows.h>

namespace zenny::core
{
std::expected<std::vector<std::uint8_t>, std::string> captureContextWindow()
{
    POINT point{};
    if (!GetCursorPos(&point)) {
        return std::unexpected("cannot get cursor position");
    }
    HWND window = GetAncestor(WindowFromPoint(point), GA_ROOT);
    RECT rect{};
    if (!window || !GetWindowRect(window, &rect)) {
        return std::unexpected("cannot locate window under cursor");
    }
    const int x = std::max<int>(rect.left, GetSystemMetrics(SM_XVIRTUALSCREEN));
    const int y = std::max<int>(rect.top, GetSystemMetrics(SM_YVIRTUALSCREEN));
    const int right =
        std::min<int>(rect.right, GetSystemMetrics(SM_XVIRTUALSCREEN) +
                                      GetSystemMetrics(SM_CXVIRTUALSCREEN));
    const int bottom =
        std::min<int>(rect.bottom, GetSystemMetrics(SM_YVIRTUALSCREEN) +
                                       GetSystemMetrics(SM_CYVIRTUALSCREEN));
    const int width = right - x, height = bottom - y;
    if (width <= 0 || height <= 0 ||
        static_cast<long long>(width) * height > 40000000)
    {
        return std::unexpected("invalid window capture bounds");
    }
    HDC screen = GetDC(nullptr);
    if (!screen) {
        return std::unexpected("cannot open screen device");
    }
    const auto releaseScreen = [](HDC handle) { ReleaseDC(nullptr, handle); };
    const std::unique_ptr<std::remove_pointer_t<HDC>, decltype(releaseScreen)>
        screenGuard(screen, releaseScreen);
    HDC dc = CreateCompatibleDC(screen);
    const auto deleteDc = [](HDC handle) { DeleteDC(handle); };
    const std::unique_ptr<std::remove_pointer_t<HDC>, decltype(deleteDc)>
        dcGuard(dc, deleteDc);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void *pixels = nullptr;
    HBITMAP bitmap = dc ? CreateDIBSection(screen, &info, DIB_RGB_COLORS,
                                           &pixels, nullptr, 0)
                        : nullptr;
    if (!bitmap) {
        return std::unexpected("cannot allocate screenshot");
    }
    const auto deleteBitmap = [](HBITMAP handle) { DeleteObject(handle); };
    const std::unique_ptr<std::remove_pointer_t<HBITMAP>,
                          decltype(deleteBitmap)>
        bitmapGuard(bitmap, deleteBitmap);
    auto old = SelectObject(dc, bitmap);
    if (!old || old == HGDI_ERROR) {
        return std::unexpected("cannot select screenshot bitmap");
    }

    struct RestoreSelection
    {
        HDC dc;
        HGDIOBJ previous;

        ~RestoreSelection()
        {
            SelectObject(dc, previous);
        }
    } restore{dc, old};

    const bool ok = BitBlt(dc, 0, 0, width, height, screen, x, y,
                           SRCCOPY | CAPTUREBLT) != 0;
    if (!ok) {
        return std::unexpected("screen capture failed");
    }
    const auto pixelSize = static_cast<std::size_t>(width) * height * 4;
    BITMAPFILEHEADER file{};
    file.bfType = 0x4d42;
    file.bfOffBits = sizeof(file) + sizeof(info.bmiHeader);
    file.bfSize = static_cast<DWORD>(file.bfOffBits + pixelSize);
    std::vector<std::uint8_t> result(file.bfSize);
    std::memcpy(result.data(), &file, sizeof(file));
    std::memcpy(result.data() + sizeof(file), &info.bmiHeader,
                sizeof(info.bmiHeader));
    std::memcpy(result.data() + file.bfOffBits, pixels, pixelSize);
    return result;
}

namespace
{
struct ComRelease
{
    void operator()(IUnknown *ptr) const
    {
        if (ptr) {
            ptr->Release();
        }
    }
};

template <typename T>
using ComPtr = std::unique_ptr<T, ComRelease>;

std::string bstrToUtf8(BSTR bstr)
{
    if (!bstr) {
        return {};
    }
    const UINT wideLen = SysStringLen(bstr);
    if (wideLen == 0) {
        return {};
    }
    const int needed =
        WideCharToMultiByte(CP_UTF8, 0, bstr, static_cast<int>(wideLen),
                            nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string utf8(static_cast<std::size_t>(needed), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0, bstr, static_cast<int>(wideLen),
                            utf8.data(), needed, nullptr, nullptr) <= 0)
    {
        return {};
    }
    return utf8;
}

std::string trimAsciiWhitespace(std::string_view sv)
{
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' ||
                           sv.front() == '\r' || sv.front() == '\n'))
    {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' ||
                           sv.back() == '\r' || sv.back() == '\n'))
    {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}
} // namespace

std::expected<std::string, std::string> readContextWindowText()
{
    const HRESULT initHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool needUninit = (initHr == S_OK || initHr == S_FALSE);
    if (FAILED(initHr) && initHr != RPC_E_CHANGED_MODE) {
        return std::unexpected("cannot initialize COM for UIA");
    }

    struct ComScope
    {
        bool uninit = false;

        ~ComScope()
        {
            if (uninit) {
                CoUninitialize();
            }
        }
    } comScope{needUninit};

    IUIAutomation *rawUia = nullptr;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr,
                                CLSCTX_INPROC_SERVER, IID_IUIAutomation,
                                reinterpret_cast<void **>(&rawUia))) ||
        !rawUia)
    {
        return std::unexpected("cannot create IUIAutomation instance");
    }
    ComPtr<IUIAutomation> uia(rawUia);

    // Bound the cross-process UIA calls so an unresponsive target application
    // cannot block the caller indefinitely.
    IUIAutomation2 *rawUia2 = nullptr;
    if (SUCCEEDED(uia->QueryInterface(IID_IUIAutomation2,
                                      reinterpret_cast<void **>(&rawUia2))) &&
        rawUia2)
    {
        ComPtr<IUIAutomation2> uia2(rawUia2);
        (void)uia2->put_ConnectionTimeout(2000);
        (void)uia2->put_TransactionTimeout(2000);
    }

    HWND targetHwnd = GetForegroundWindow();
    if (!targetHwnd) {
        POINT point{};
        if (GetCursorPos(&point)) {
            targetHwnd = GetAncestor(WindowFromPoint(point), GA_ROOT);
        }
    }
    if (!targetHwnd) {
        return std::unexpected("no foreground window for UIA");
    }

    IUIAutomationElement *rawRoot = nullptr;
    if (FAILED(uia->ElementFromHandle(targetHwnd, &rawRoot)) || !rawRoot) {
        return std::unexpected("cannot resolve UIA root element");
    }
    ComPtr<IUIAutomationElement> root(rawRoot);

    IUIAutomationCondition *rawTrueCond = nullptr;
    if (FAILED(uia->CreateTrueCondition(&rawTrueCond)) || !rawTrueCond) {
        return std::unexpected("cannot create UIA condition");
    }
    ComPtr<IUIAutomationCondition> trueCond(rawTrueCond);

    IUIAutomationTreeWalker *rawWalker = nullptr;
    if (FAILED(uia->get_ControlViewWalker(&rawWalker)) || !rawWalker) {
        return std::unexpected("cannot get UIA control view walker");
    }
    ComPtr<IUIAutomationTreeWalker> walker(rawWalker);

    struct QueueItem
    {
        ComPtr<IUIAutomationElement> elem;
        int depth = 0;
    };

    std::deque<QueueItem> queue;
    queue.push_back({std::move(root), 0});

    std::string collected;
    std::unordered_set<std::string> seen;
    constexpr int kMaxNodes = 350;
    constexpr int kMaxDepth = 12;
    constexpr std::size_t kMaxBytes = 12000;
    int visited = 0;

    const auto appendText = [&](std::string text) {
        text = trimAsciiWhitespace(text);
        if (text.empty()) {
            return;
        }
        if (!seen.insert(text).second) {
            return;
        }
        if (!collected.empty()) {
            collected += '\n';
        }
        if (collected.size() + text.size() > kMaxBytes) {
            collected.append(text, 0, kMaxBytes - collected.size());
        }
        else {
            collected += text;
        }
    };

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!queue.empty() && visited < kMaxNodes &&
           collected.size() < kMaxBytes &&
           std::chrono::steady_clock::now() < deadline)
    {
        auto current = std::move(queue.front());
        queue.pop_front();
        ++visited;

        // The focused control is the one being corrected. Feeding its own
        // text back as context would only anchor the model to the current
        // wording, so its text content is skipped (its accessible name, which
        // is usually a label, is still collected).
        BOOL keyboardFocus = FALSE;
        const bool focused =
            SUCCEEDED(
                current.elem->get_CurrentHasKeyboardFocus(&keyboardFocus)) &&
            keyboardFocus != FALSE;

        IUnknown *rawTextUnk = nullptr;
        if (!focused &&
            SUCCEEDED(current.elem->GetCurrentPattern(UIA_TextPatternId,
                                                      &rawTextUnk)) &&
            rawTextUnk)
        {
            ComPtr<IUnknown> unk(rawTextUnk);
            IUIAutomationTextPattern *rawTextPat = nullptr;
            if (SUCCEEDED(unk->QueryInterface(
                    IID_IUIAutomationTextPattern,
                    reinterpret_cast<void **>(&rawTextPat))) &&
                rawTextPat)
            {
                ComPtr<IUIAutomationTextPattern> textPat(rawTextPat);
                IUIAutomationTextRange *rawRange = nullptr;
                if (SUCCEEDED(textPat->get_DocumentRange(&rawRange)) &&
                    rawRange)
                {
                    ComPtr<IUIAutomationTextRange> range(rawRange);
                    BSTR bstr = nullptr;
                    if (SUCCEEDED(range->GetText(4000, &bstr)) && bstr) {
                        appendText(bstrToUtf8(bstr));
                        SysFreeString(bstr);
                    }
                }
            }
        }

        IUnknown *rawValUnk = nullptr;
        if (!focused &&
            SUCCEEDED(current.elem->GetCurrentPattern(UIA_ValuePatternId,
                                                      &rawValUnk)) &&
            rawValUnk)
        {
            ComPtr<IUnknown> unk(rawValUnk);
            IUIAutomationValuePattern *rawValPat = nullptr;
            if (SUCCEEDED(unk->QueryInterface(
                    IID_IUIAutomationValuePattern,
                    reinterpret_cast<void **>(&rawValPat))) &&
                rawValPat)
            {
                ComPtr<IUIAutomationValuePattern> valPat(rawValPat);
                BSTR bstr = nullptr;
                if (SUCCEEDED(valPat->get_CurrentValue(&bstr)) && bstr) {
                    appendText(bstrToUtf8(bstr));
                    SysFreeString(bstr);
                }
            }
        }

        BSTR nameBstr = nullptr;
        if (SUCCEEDED(current.elem->get_CurrentName(&nameBstr)) && nameBstr) {
            appendText(bstrToUtf8(nameBstr));
            SysFreeString(nameBstr);
        }

        if (current.depth < kMaxDepth &&
            visited + static_cast<int>(queue.size()) < kMaxNodes)
        {
            IUIAutomationElement *rawChild = nullptr;
            if (SUCCEEDED(walker->GetFirstChildElement(current.elem.get(),
                                                       &rawChild)) &&
                rawChild)
            {
                ComPtr<IUIAutomationElement> child(rawChild);
                while (child &&
                       visited + static_cast<int>(queue.size()) < kMaxNodes &&
                       std::chrono::steady_clock::now() < deadline)
                {
                    IUIAutomationElement *rawNext = nullptr;
                    (void)walker->GetNextSiblingElement(child.get(), &rawNext);
                    queue.push_back({std::move(child), current.depth + 1});
                    child.reset(rawNext);
                }
            }
        }
    }

    if (collected.size() < 4) {
        return std::unexpected("UIA returned insufficient text");
    }
    return collected;
}
} // namespace zenny::core
