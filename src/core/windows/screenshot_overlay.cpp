#include "../screenshot.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <windows.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace zenny::core
{
namespace
{
using Microsoft::WRL::ComPtr;

constexpr UINT kMsgShow = WM_APP + 20;
constexpr UINT kMsgCancel = WM_APP + 21;
constexpr UINT kMsgOcrDone = WM_APP + 22;
constexpr UINT_PTR kTimerStatus = 10;
constexpr wchar_t kClassName[] = L"ZennyScreenshotOverlayClass";

std::wstring utf8ToWide(std::string_view text)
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

std::string wideToUtf8(std::wstring_view text)
{
    if (text.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                         static_cast<int>(text.size()), nullptr,
                                         0, nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        result.data(), size, nullptr, nullptr);
    return result;
}

D2D1_RECT_F normalizeRect(float x1, float y1, float x2, float y2)
{
    return D2D1::RectF(std::min(x1, x2), std::min(y1, y2), std::max(x1, x2),
                       std::max(y1, y2));
}

D2D1_RECT_F clampRect(const D2D1_RECT_F &rect, float width, float height)
{
    const float left = std::clamp(rect.left, 0.0f, width);
    const float top = std::clamp(rect.top, 0.0f, height);
    const float right = std::clamp(rect.right, left, width);
    const float bottom = std::clamp(rect.bottom, top, height);
    return D2D1::RectF(left, top, right, bottom);
}

struct Annotation
{
    enum class Kind
    {
        Rectangle,
        Arrow,
        Text,
    };

    Kind kind = Kind::Rectangle;
    float x1 = 0;
    float y1 = 0;
    float x2 = 0;
    float y2 = 0;
    std::string text;
    float fontSize = 20.0f;
};

struct ToolButton
{
    int id = 0;
    std::wstring label;
    D2D1_RECT_F rect{};
    bool active = false;
};

struct OcrRegionView
{
    D2D1_RECT_F box{};
    std::wstring text;
    ComPtr<IDWriteTextLayout> layout;
    ComPtr<IDWriteTextFormat> format;
};

struct OcrOutcome
{
    bool ok = false;
    ScreenshotOcrResult result;
    std::string error;
};

struct DibSection
{
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
    void *bits = nullptr;

    DibSection() = default;
    DibSection(const DibSection &) = delete;
    DibSection &operator=(const DibSection &) = delete;

    ~DibSection()
    {
        if (dc && previous) {
            SelectObject(dc, previous);
        }
        if (bitmap) {
            DeleteObject(bitmap);
        }
        if (dc) {
            DeleteDC(dc);
        }
    }

    bool create(int width, int height)
    {
        dc = CreateCompatibleDC(nullptr);
        if (!dc) {
            return false;
        }
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bitmap || !bits) {
            return false;
        }
        previous = SelectObject(dc, bitmap);
        return previous && previous != HGDI_ERROR;
    }
};

class Win32ScreenshotOverlay final : public ScreenshotOverlay
{
public:
    Win32ScreenshotOverlay()
    {
        std::promise<bool> ready;
        auto future = ready.get_future();
        m_thread = std::thread([this, ready = std::move(ready)]() mutable {
            runLoop(std::move(ready));
        });
        m_ready = future.get();
    }

    ~Win32ScreenshotOverlay() override
    {
        {
            std::lock_guard lock(m_mutex);
            m_stopping = true;
            if (m_hwnd) {
                PostMessageW(m_hwnd, WM_CLOSE, 0, 0);
            }
        }
        if (m_thread.joinable()) {
            m_thread.join();
        }
        if (m_ocrThread.joinable()) {
            m_ocrThread.join();
        }
    }

    void show(ScreenshotRequest request) override
    {
        HWND hwnd = nullptr;
        {
            std::lock_guard lock(m_mutex);
            m_pendingRequest = std::move(request);
            hwnd = m_hwnd;
        }
        if (hwnd) {
            PostMessageW(hwnd, kMsgShow, 0, 0);
        }
    }

    void cancel() override
    {
        HWND hwnd = nullptr;
        {
            std::lock_guard lock(m_mutex);
            hwnd = m_hwnd;
        }
        if (hwnd) {
            PostMessageW(hwnd, kMsgCancel, 0, 0);
        }
    }

private:
    enum class DragMode
    {
        None,
        NewSelection,
        MoveSelection,
        ResizeSelection,
        Annotate,
        OcrSelect,
    };

    enum class ButtonId
    {
        Select,
        Rectangle,
        Arrow,
        Text,
        Undo,
        Ocr,
        AskAi,
        Copy,
        Save,
        Close,
    };

    static LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wParam,
                                       LPARAM lParam)
    {
        if (msg == WM_NCCREATE) {
            const auto *cs = reinterpret_cast<const CREATESTRUCTW *>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        }
        auto *self = reinterpret_cast<Win32ScreenshotOverlay *>(
            GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) {
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
        return self->handleMessage(hwnd, msg, wParam, lParam);
    }

    static LRESULT CALLBACK editProc(HWND hwnd, UINT msg, WPARAM wParam,
                                     LPARAM lParam)
    {
        auto *self = reinterpret_cast<Win32ScreenshotOverlay *>(
            GetWindowLongPtrW(GetParent(hwnd), GWLP_USERDATA));
        if (self &&
            (msg == WM_KEYDOWN || msg == WM_CHAR || msg == WM_SYSKEYDOWN))
        {
            if (wParam == VK_RETURN || wParam == L'\r') {
                self->commitTextEdit();
                return 0;
            }
            if (wParam == VK_ESCAPE || wParam == 0x1B) {
                self->cancelTextEdit();
                return 0;
            }
        }
        if (self && self->m_editPreviousProc) {
            return CallWindowProcW(self->m_editPreviousProc, hwnd, msg, wParam,
                                   lParam);
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    void runLoop(std::promise<bool> ready)
    {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        HINSTANCE instance = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = &Win32ScreenshotOverlay::windowProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_CROSS));
        wc.lpszClassName = kClassName;
        RegisterClassExW(&wc);

        HWND hwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kClassName, L"Zenny Screenshot",
            WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, this);
        {
            std::lock_guard lock(m_mutex);
            m_hwnd = hwnd;
        }
        m_editBrush = CreateSolidBrush(RGB(35, 35, 38));
        initializeGraphics();
        {
            std::lock_guard lock(m_mutex);
            m_readySet = true;
        }
        ready.set_value(hwnd != nullptr);
        if (!hwnd) {
            cleanup();
            CoUninitialize();
            return;
        }

        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        cleanup();
        CoUninitialize();
    }

    void cleanup()
    {
        destroyTextEdit(false);
        if (m_ocrThread.joinable()) {
            m_ocrThread.join();
        }
        if (m_editBrush) {
            DeleteObject(m_editBrush);
            m_editBrush = nullptr;
        }
        discardGraphics();
        m_uiFormat.Reset();
        m_smallFormat.Reset();
        m_dwrite.Reset();
        m_factory.Reset();
        m_snapshot.Reset();
        m_request = {};
    }

    void initializeGraphics()
    {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                     m_factory.GetAddressOf())))
        {
            return;
        }
        if (FAILED(DWriteCreateFactory(
                DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown **>(m_dwrite.GetAddressOf()))))
        {
            return;
        }
        m_dwrite->CreateTextFormat(
            L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 14.0f,
            L"zh-CN", &m_uiFormat);
        m_dwrite->CreateTextFormat(
            L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.0f,
            L"zh-CN", &m_smallFormat);
        if (m_uiFormat) {
            m_uiFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            m_uiFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            m_uiFormat->SetParagraphAlignment(
                DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        if (m_smallFormat) {
            m_smallFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
    }

    void ensureGraphics()
    {
        if (!m_hwnd || !m_factory || !m_dwrite) {
            return;
        }
        RECT rc{};
        GetClientRect(m_hwnd, &rc);
        const UINT width = static_cast<UINT>(std::max(0L, rc.right - rc.left));
        const UINT height = static_cast<UINT>(std::max(0L, rc.bottom - rc.top));
        if (width == 0 || height == 0) {
            return;
        }
        if (!m_renderTarget) {
            const D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps =
                D2D1::HwndRenderTargetProperties(
                    m_hwnd, D2D1::SizeU(width, height),
                    D2D1_PRESENT_OPTIONS_IMMEDIATELY);
            m_factory->CreateHwndRenderTarget(D2D1::RenderTargetProperties(),
                                              hwndProps, &m_renderTarget);
            if (m_renderTarget) {
                m_renderTarget->SetDpi(96.0f, 96.0f);
                m_renderTarget->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1),
                                                      &m_brush);
            }
        }
        if (m_renderTarget && !m_snapshot && !m_request.desktop.empty()) {
            const D2D1_SIZE_U size =
                D2D1::SizeU(static_cast<UINT32>(m_request.desktop.width),
                            static_cast<UINT32>(m_request.desktop.height));
            const D2D1_BITMAP_PROPERTIES properties = D2D1::BitmapProperties(
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                  D2D1_ALPHA_MODE_IGNORE),
                96.0f, 96.0f);
            m_renderTarget->CreateBitmap(
                size, m_request.desktop.pixels.data(),
                static_cast<UINT32>(m_request.desktop.stride), properties,
                &m_snapshot);
        }
    }

    void discardGraphics()
    {
        m_brush.Reset();
        m_snapshot.Reset();
        m_renderTarget.Reset();
    }

    void onShow()
    {
        std::optional<ScreenshotRequest> request;
        {
            std::lock_guard lock(m_mutex);
            request = std::move(m_pendingRequest);
            m_pendingRequest.reset();
        }
        if (!request || request->desktop.empty()) {
            return;
        }
        if (m_ocrThread.joinable()) {
            m_ocrThread.join();
        }
        if (m_showing) {
            hideOverlay(false);
        }
        m_request = std::move(*request);
        m_showing = true;
        m_desktopWidth = m_request.desktop.width;
        m_desktopHeight = m_request.desktop.height;
        m_hasSelection = false;
        m_selection = {};
        m_annotations.clear();
        m_buttons.clear();
        m_tool = ButtonId::Select;
        m_dragMode = DragMode::None;
        m_hoveredButton = -1;
        m_pressedButton = -1;
        clearOcrState();
        clearStatus();
        m_ocrOutcome.reset();
        discardGraphics();

        SetWindowPos(m_hwnd, HWND_TOPMOST, m_request.desktop.originX,
                     m_request.desktop.originY, m_desktopWidth, m_desktopHeight,
                     SWP_SHOWWINDOW);
        ShowWindow(m_hwnd, SW_SHOW);
        SetForegroundWindow(m_hwnd);
        SetFocus(m_hwnd);
        ensureGraphics();
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }

    void hideOverlay(bool finished = true)
    {
        if (!m_showing) {
            return;
        }
        destroyTextEdit(false);
        if (GetCapture() == m_hwnd) {
            ReleaseCapture();
        }
        KillTimer(m_hwnd, kTimerStatus);
        ShowWindow(m_hwnd, SW_HIDE);
        m_showing = false;
        m_dragMode = DragMode::None;
        if (finished && m_request.onFinished) {
            auto callback = std::move(m_request.onFinished);
            m_request.onFinished = {};
            callback();
        }
    }

    void clearOcrState()
    {
        ++m_ocrEpoch;
        m_ocrActive = false;
        m_ocrBusy = false;
        m_ocrViews.clear();
        m_ocrResultText.clear();
        m_ocrSelectedRegion = -1;
        m_ocrSelectionAnchor = 0;
        m_ocrSelectionCurrent = 0;
    }

    void clearOcrViewsOnly()
    {
        ++m_ocrEpoch;
        m_ocrActive = false;
        m_ocrBusy = false;
        m_ocrViews.clear();
        m_ocrResultText.clear();
        m_ocrSelectedRegion = -1;
        m_ocrSelectionAnchor = 0;
        m_ocrSelectionCurrent = 0;
    }

    bool isChinese() const
    {
        return m_request.chinese;
    }

    std::wstring tr(const wchar_t *zh, const wchar_t *en) const
    {
        return isChinese() ? std::wstring(zh) : std::wstring(en);
    }

    void setStatus(std::wstring message, bool error)
    {
        m_status = std::move(message);
        m_statusError = error;
        if (m_hwnd) {
            KillTimer(m_hwnd, kTimerStatus);
            SetTimer(m_hwnd, kTimerStatus, 3500, nullptr);
            InvalidateRect(m_hwnd, nullptr, FALSE);
        }
    }

    void clearStatus()
    {
        m_status.clear();
        m_statusError = false;
    }

    void setSelection(float x1, float y1, float x2, float y2)
    {
        D2D1_RECT_F rect = normalizeRect(x1, y1, x2, y2);
        rect = clampRect(rect, static_cast<float>(m_desktopWidth),
                         static_cast<float>(m_desktopHeight));
        m_selection = rect;
        m_hasSelection = (rect.right - rect.left) >= 3.0f &&
                         (rect.bottom - rect.top) >= 3.0f;
        if (!m_hasSelection) {
            m_selection = {};
        }
    }

    void clearSelectionContent()
    {
        m_annotations.clear();
        clearOcrState();
        clearStatus();
    }

    // ---- graphics helpers ----

    void fillRect(const D2D1_RECT_F &rect, D2D1_COLOR_F color)
    {
        if (!m_renderTarget || !m_brush) {
            return;
        }
        m_brush->SetColor(color);
        m_renderTarget->FillRectangle(rect, m_brush.Get());
    }

    void fillRoundedRect(const D2D1_RECT_F &rect, float radius,
                         D2D1_COLOR_F color)
    {
        if (!m_renderTarget || !m_brush) {
            return;
        }
        m_brush->SetColor(color);
        m_renderTarget->FillRoundedRectangle(
            D2D1::RoundedRect(rect, radius, radius), m_brush.Get());
    }

    void drawTextLine(
        IDWriteTextFormat *format, std::wstring_view text,
        const D2D1_RECT_F &rect, D2D1_COLOR_F color,
        DWRITE_TEXT_ALIGNMENT alignment = DWRITE_TEXT_ALIGNMENT_LEADING)
    {
        if (!m_renderTarget || !m_brush || !m_dwrite || !format || text.empty())
        {
            return;
        }
        ComPtr<IDWriteTextLayout> layout;
        m_dwrite->CreateTextLayout(
            text.data(), static_cast<UINT32>(text.size()), format,
            std::max(rect.right - rect.left, 1.0f),
            std::max(rect.bottom - rect.top, 1.0f), &layout);
        if (!layout) {
            return;
        }
        layout->SetTextAlignment(alignment);
        layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        m_brush->SetColor(color);
        m_renderTarget->DrawTextLayout(D2D1::Point2F(rect.left, rect.top),
                                       layout.Get(), m_brush.Get(),
                                       D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    float measureText(IDWriteTextFormat *format, std::wstring_view text)
    {
        if (!m_dwrite || !format || text.empty()) {
            return 0.0f;
        }
        ComPtr<IDWriteTextLayout> layout;
        m_dwrite->CreateTextLayout(text.data(),
                                   static_cast<UINT32>(text.size()), format,
                                   4096.0f, 100.0f, &layout);
        if (!layout) {
            return 0.0f;
        }
        layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        UINT32 count = 0;
        layout->HitTestTextRange(0, static_cast<UINT32>(text.size()), 0.0f,
                                 0.0f, nullptr, 0, &count);
        float width = 0.0f;
        if (count > 0) {
            std::vector<DWRITE_HIT_TEST_METRICS> metrics(count);
            UINT32 actual = 0;
            if (SUCCEEDED(layout->HitTestTextRange(
                    0, static_cast<UINT32>(text.size()), 0.0f, 0.0f,
                    metrics.data(), count, &actual)))
            {
                for (UINT32 i = 0; i < actual; ++i) {
                    width = std::max(width, metrics[i].left + metrics[i].width);
                }
            }
        }
        if (width <= 0.0f) {
            DWRITE_TEXT_METRICS metrics{};
            layout->GetMetrics(&metrics);
            width = metrics.widthIncludingTrailingWhitespace;
        }
        return width;
    }

    ComPtr<IDWriteTextFormat> createFormat(float fontSize)
    {
        ComPtr<IDWriteTextFormat> format;
        if (m_dwrite) {
            m_dwrite->CreateTextFormat(
                L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, fontSize,
                L"zh-CN", &format);
            if (format) {
                format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
            }
        }
        return format;
    }

    void drawAnnotation(ID2D1RenderTarget *target, ID2D1SolidColorBrush *brush,
                        IDWriteFactory *dwrite, const Annotation &annotation,
                        D2D1_POINT_2F offset)
    {
        if (!target || !brush || !dwrite) {
            return;
        }
        const D2D1_COLOR_F accent = D2D1::ColorF(1.0f, 0.23f, 0.19f, 1.0f);
        brush->SetColor(accent);
        if (annotation.kind == Annotation::Kind::Rectangle) {
            const D2D1_RECT_F rect = normalizeRect(
                annotation.x1 + offset.x, annotation.y1 + offset.y,
                annotation.x2 + offset.x, annotation.y2 + offset.y);
            target->DrawRectangle(rect, brush, 3.0f);
            return;
        }
        if (annotation.kind == Annotation::Kind::Arrow) {
            const D2D1_POINT_2F start = D2D1::Point2F(annotation.x1 + offset.x,
                                                      annotation.y1 + offset.y);
            const D2D1_POINT_2F end = D2D1::Point2F(annotation.x2 + offset.x,
                                                    annotation.y2 + offset.y);
            target->DrawLine(start, end, brush, 3.0f);
            const float angle = std::atan2(end.y - start.y, end.x - start.x);
            const float length = 16.0f;
            constexpr float spread = 0.55f;
            const D2D1_POINT_2F left =
                D2D1::Point2F(end.x - length * std::cos(angle - spread),
                              end.y - length * std::sin(angle - spread));
            const D2D1_POINT_2F right =
                D2D1::Point2F(end.x - length * std::cos(angle + spread),
                              end.y - length * std::sin(angle + spread));
            target->DrawLine(end, left, brush, 3.0f);
            target->DrawLine(end, right, brush, 3.0f);
            return;
        }
        const std::wstring text = utf8ToWide(annotation.text);
        if (text.empty()) {
            return;
        }
        ComPtr<IDWriteTextFormat> format;
        dwrite->CreateTextFormat(
            L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            annotation.fontSize, L"zh-CN", &format);
        if (!format) {
            return;
        }
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        ComPtr<IDWriteTextLayout> layout;
        dwrite->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()),
                                 format.Get(), 3000.0f,
                                 annotation.fontSize * 2.5f, &layout);
        if (!layout) {
            return;
        }
        const D2D1_POINT_2F origin =
            D2D1::Point2F(annotation.x1 + offset.x, annotation.y1 + offset.y);
        brush->SetColor(D2D1::ColorF(0, 0, 0, 0.85f));
        target->DrawTextLayout(D2D1::Point2F(origin.x + 2.0f, origin.y + 2.0f),
                               layout.Get(), brush,
                               D2D1_DRAW_TEXT_OPTIONS_CLIP);
        brush->SetColor(D2D1::ColorF(1, 1, 1, 1));
        target->DrawTextLayout(origin, layout.Get(), brush,
                               D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    // ---- toolbar ----

    void layoutToolbar()
    {
        m_buttons.clear();
        m_toolbarRect = {};
        if (!m_hasSelection || !m_uiFormat) {
            return;
        }

        struct ButtonDef
        {
            ButtonId id;
            const wchar_t *zh;
            const wchar_t *en;
        };

        const std::vector<ButtonDef> defs = {
            {ButtonId::Select, L"框选", L"Select"},
            {ButtonId::Rectangle, L"矩形", L"Rect"},
            {ButtonId::Arrow, L"箭头", L"Arrow"},
            {ButtonId::Text, L"文字", L"Text"},
            {ButtonId::Undo, L"撤销", L"Undo"},
            {ButtonId::Ocr,
             m_ocrActive ? L"复制文字" : (m_ocrBusy ? L"识别中..." : L"OCR"),
             m_ocrActive ? L"Copy Text" : (m_ocrBusy ? L"OCR..." : L"OCR")},
            {ButtonId::AskAi, L"问 AI", L"Ask AI"},
            {ButtonId::Copy, L"复制", L"Copy"},
            {ButtonId::Save, L"保存", L"Save"},
            {ButtonId::Close, L"关闭", L"Close"},
        };
        constexpr float gap = 4.0f;
        constexpr float padding = 6.0f;
        constexpr float height = 32.0f;
        float total = padding * 2.0f;
        std::vector<float> widths;
        widths.reserve(defs.size());
        for (const auto &def : defs) {
            const std::wstring label = isChinese() ? def.zh : def.en;
            const float width = std::max(
                38.0f, std::ceil(measureText(m_uiFormat.Get(), label)) + 18.0f);
            widths.push_back(width);
            total += width + gap;
        }
        total -= gap;
        const float screenWidth = static_cast<float>(m_desktopWidth);
        const float screenHeight = static_cast<float>(m_desktopHeight);
        const float barHeight = height + 12.0f;
        float barX = std::clamp(m_selection.left, 4.0f,
                                std::max(4.0f, screenWidth - total - 4.0f));
        float barY = m_selection.bottom + 10.0f;
        if (barY + barHeight > screenHeight - 4.0f) {
            barY = m_selection.top - 10.0f - barHeight;
        }
        if (barY < 4.0f) {
            barY = std::clamp(screenHeight - barHeight - 4.0f, 4.0f,
                              std::max(4.0f, screenHeight - barHeight - 4.0f));
        }
        m_toolbarRect = D2D1::RectF(barX, barY, barX + total, barY + barHeight);
        float x = barX + padding;
        const float y = barY + 6.0f;
        for (std::size_t i = 0; i < defs.size(); ++i) {
            ToolButton button;
            button.id = static_cast<int>(defs[i].id);
            button.label = isChinese() ? defs[i].zh : defs[i].en;
            button.rect = D2D1::RectF(x, y, x + widths[i], y + height);
            button.active =
                (static_cast<int>(m_tool) == button.id &&
                 button.id <= static_cast<int>(ButtonId::Text)) ||
                (button.id == static_cast<int>(ButtonId::Ocr) && m_ocrActive);
            m_buttons.push_back(std::move(button));
            x += widths[i] + gap;
        }
    }

    int hitButton(float x, float y) const
    {
        for (const auto &button : m_buttons) {
            if (x >= button.rect.left && x <= button.rect.right &&
                y >= button.rect.top && y <= button.rect.bottom)
            {
                return button.id;
            }
        }
        return -1;
    }

    bool pointInSelection(float x, float y) const
    {
        return m_hasSelection && x >= m_selection.left &&
               x <= m_selection.right && y >= m_selection.top &&
               y <= m_selection.bottom;
    }

    // ---- selection handles ----

    D2D1_POINT_2F handlePoint(int handle) const
    {
        switch (handle) {
        case 0:
            return D2D1::Point2F(m_selection.left, m_selection.top);
        case 1:
            return D2D1::Point2F((m_selection.left + m_selection.right) / 2.0f,
                                 m_selection.top);
        case 2:
            return D2D1::Point2F(m_selection.right, m_selection.top);
        case 3:
            return D2D1::Point2F(m_selection.right,
                                 (m_selection.top + m_selection.bottom) / 2.0f);
        case 4:
            return D2D1::Point2F(m_selection.right, m_selection.bottom);
        case 5:
            return D2D1::Point2F((m_selection.left + m_selection.right) / 2.0f,
                                 m_selection.bottom);
        case 6:
            return D2D1::Point2F(m_selection.left, m_selection.bottom);
        case 7:
            return D2D1::Point2F(m_selection.left,
                                 (m_selection.top + m_selection.bottom) / 2.0f);
        default:
            return D2D1::Point2F(-1000.0f, -1000.0f);
        }
    }

    int hitHandle(float x, float y) const
    {
        if (!m_hasSelection) {
            return -1;
        }
        for (int i = 0; i < 8; ++i) {
            const D2D1_POINT_2F point = handlePoint(i);
            if (std::abs(x - point.x) <= 7.0f && std::abs(y - point.y) <= 7.0f)
            {
                return i;
            }
        }
        return -1;
    }

    // ---- text edit ----

    void openTextEdit(float x, float y)
    {
        if (!m_hasSelection || !pointInSelection(x, y)) {
            return;
        }
        destroyTextEdit(false);
        m_editX = x;
        m_editY = y;
        const int left = static_cast<int>(std::round(x));
        const int top = static_cast<int>(std::round(y));
        const int maxWidth =
            std::max(80, static_cast<int>(m_selection.right) - left - 4);
        const int width = std::min(
            260, std::max(140, std::min(maxWidth, m_desktopWidth - left)));
        const int height = 34;
        m_editFont = CreateFontW(
            -20, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
        m_editHwnd = CreateWindowExW(
            0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, left, top,
            width, height, m_hwnd, reinterpret_cast<HMENU>(1),
            GetModuleHandleW(nullptr), nullptr);
        if (!m_editHwnd) {
            if (m_editFont) {
                DeleteObject(m_editFont);
                m_editFont = nullptr;
            }
            return;
        }
        SetWindowLongPtrW(m_editHwnd, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(this));
        if (m_editFont) {
            SendMessageW(m_editHwnd, WM_SETFONT,
                         reinterpret_cast<WPARAM>(m_editFont), TRUE);
        }
        m_editPreviousProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
            m_editHwnd, GWLP_WNDPROC,
            reinterpret_cast<LONG_PTR>(&Win32ScreenshotOverlay::editProc)));
        SetFocus(m_editHwnd);
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }

    void commitTextEdit()
    {
        if (!m_editHwnd) {
            return;
        }
        const int length = GetWindowTextLengthW(m_editHwnd);
        std::wstring text(static_cast<std::size_t>(std::max(0, length)), L'\0');
        if (length > 0) {
            GetWindowTextW(m_editHwnd, text.data(), length + 1);
        }
        const float x = m_editX;
        const float y = m_editY;
        destroyTextEdit(false);
        const auto first = text.find_first_not_of(L" \t\r\n");
        if (first != std::wstring::npos) {
            const auto last = text.find_last_not_of(L" \t\r\n");
            Annotation annotation;
            annotation.kind = Annotation::Kind::Text;
            annotation.x1 = x;
            annotation.y1 = y;
            annotation.text = wideToUtf8(text.substr(first, last - first + 1));
            annotation.fontSize = 20.0f;
            m_annotations.push_back(std::move(annotation));
        }
        if (m_hwnd) {
            SetFocus(m_hwnd);
        }
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }

    void cancelTextEdit()
    {
        destroyTextEdit(false);
        if (m_hwnd) {
            SetFocus(m_hwnd);
        }
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }

    void destroyTextEdit(bool)
    {
        if (m_editHwnd) {
            HWND edit = m_editHwnd;
            m_editHwnd = nullptr;
            m_editPreviousProc = nullptr;
            DestroyWindow(edit);
        }
        if (m_editFont) {
            DeleteObject(m_editFont);
            m_editFont = nullptr;
        }
    }

    // ---- OCR ----

    void startOcr()
    {
        if (!m_hasSelection || !m_request.recognizePng || m_ocrBusy) {
            return;
        }
        if (m_ocrThread.joinable()) {
            m_ocrThread.join();
        }
        clearOcrViewsOnly();
        m_ocrBusy = true;
        clearStatus();
        const int x = static_cast<int>(std::round(m_selection.left));
        const int y = static_cast<int>(std::round(m_selection.top));
        const int width =
            static_cast<int>(std::round(m_selection.right - m_selection.left));
        const int height =
            static_cast<int>(std::round(m_selection.bottom - m_selection.top));
        const CapturedImage crop =
            cropImage(m_request.desktop, x, y, width, height);
        auto png = encodePng(crop);
        if (!png) {
            m_ocrBusy = false;
            setStatus(tr(L"OCR 失败：无法编码截图",
                         L"OCR failed: cannot encode image") +
                          L" (" + utf8ToWide(png.error()) + L")",
                      true);
            InvalidateRect(m_hwnd, nullptr, FALSE);
            return;
        }
        auto recognize = m_request.recognizePng;
        const int epoch = m_ocrEpoch;
        HWND hwnd = m_hwnd;
        m_ocrThread =
            std::thread([this, recognize = std::move(recognize),
                         png = std::move(*png), epoch, hwnd]() mutable {
                OcrOutcome outcome;
                try {
                    outcome.result = recognize(png);
                    outcome.ok = true;
                }
                catch (const std::exception &error) {
                    outcome.error = error.what();
                }
                catch (...) {
                    outcome.error = "unknown OCR error";
                }
                {
                    std::lock_guard lock(m_ocrMutex);
                    m_ocrOutcome = std::move(outcome);
                }
                PostMessageW(hwnd, kMsgOcrDone, static_cast<WPARAM>(epoch), 0);
            });
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }

    void onOcrDone(int postedEpoch)
    {
        if (postedEpoch != m_ocrEpoch) {
            return;
        }
        if (m_ocrThread.joinable()) {
            m_ocrThread.join();
        }
        std::optional<OcrOutcome> outcome;
        {
            std::lock_guard lock(m_ocrMutex);
            outcome = std::move(m_ocrOutcome);
            m_ocrOutcome.reset();
        }
        if (!m_showing || !outcome) {
            return;
        }
        m_ocrBusy = false;
        if (!outcome->ok) {
            m_ocrActive = false;
            setStatus(tr(L"OCR 失败：", L"OCR failed: ") +
                          utf8ToWide(outcome->error),
                      true);
            InvalidateRect(m_hwnd, nullptr, FALSE);
            return;
        }
        m_ocrResultText = outcome->result.text;
        m_ocrViews.clear();
        for (const auto &region : outcome->result.regions) {
            if (region.text.empty()) {
                continue;
            }
            OcrRegionView view;
            view.box = D2D1::RectF(m_selection.left + region.x,
                                   m_selection.top + region.y,
                                   m_selection.left + region.x + region.width,
                                   m_selection.top + region.y + region.height);
            view.text = utf8ToWide(region.text);
            const float fontSize =
                std::clamp(region.height * 0.72f, 11.0f, 48.0f);
            view.format = createFormat(fontSize);
            if (view.format) {
                const float width =
                    std::max(view.box.right - view.box.left + 18.0f, 32.0f);
                const float height =
                    std::max(view.box.bottom - view.box.top + 12.0f, 24.0f);
                m_dwrite->CreateTextLayout(
                    view.text.c_str(), static_cast<UINT32>(view.text.size()),
                    view.format.Get(), width, height, &view.layout);
                if (view.layout) {
                    view.layout->SetTextAlignment(
                        DWRITE_TEXT_ALIGNMENT_LEADING);
                    view.layout->SetParagraphAlignment(
                        DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
                }
            }
            if (view.layout) {
                m_ocrViews.push_back(std::move(view));
            }
        }
        m_ocrActive = true;
        m_tool = ButtonId::Select;
        m_ocrSelectedRegion = -1;
        m_ocrSelectionAnchor = 0;
        m_ocrSelectionCurrent = 0;
        clearStatus();
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }

    UINT32 hitTestOcr(const OcrRegionView &view, float x, float y) const
    {
        if (!view.layout) {
            return 0;
        }
        BOOL trailing = FALSE;
        BOOL inside = FALSE;
        DWRITE_HIT_TEST_METRICS metrics{};
        view.layout->HitTestPoint(x - view.box.left, y - view.box.top,
                                  &trailing, &inside, &metrics);
        UINT32 position = metrics.textPosition + (trailing ? 1 : 0);
        return std::min<UINT32>(position,
                                static_cast<UINT32>(view.text.size()));
    }

    int ocrRegionAt(float x, float y) const
    {
        for (std::size_t i = 0; i < m_ocrViews.size(); ++i) {
            const auto &box = m_ocrViews[i].box;
            if (x >= box.left - 3.0f && x <= box.right + 18.0f &&
                y >= box.top - 3.0f && y <= box.bottom + 3.0f)
            {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    std::string selectedOcrText() const
    {
        if (m_ocrSelectedRegion >= 0 &&
            m_ocrSelectedRegion < static_cast<int>(m_ocrViews.size()))
        {
            const auto &view =
                m_ocrViews[static_cast<std::size_t>(m_ocrSelectedRegion)];
            const UINT32 start =
                std::min(m_ocrSelectionAnchor, m_ocrSelectionCurrent);
            const UINT32 end =
                std::max(m_ocrSelectionAnchor, m_ocrSelectionCurrent);
            if (end > start && end <= view.text.size()) {
                return wideToUtf8(view.text.substr(start, end - start));
            }
        }
        return {};
    }

    void copyOcrText()
    {
        std::string text = selectedOcrText();
        if (text.empty()) {
            text = m_ocrResultText;
        }
        if (text.empty()) {
            setStatus(tr(L"没有可复制的文字", L"No text to copy"), true);
            return;
        }
        if (auto copied = setClipboardText(text); !copied) {
            setStatus(tr(L"复制文字失败：", L"Copy text failed: ") +
                          utf8ToWide(copied.error()),
                      true);
            return;
        }
        if (m_request.notify) {
            m_request.notify(isChinese() ? "OCR 文字已复制到剪贴板"
                                         : "OCR text copied to clipboard",
                             false);
        }
        hideOverlay();
    }

    // ---- composite ----

    CapturedImage renderSelectionImage()
    {
        CapturedImage result;
        if (!m_hasSelection || !m_snapshot || !m_factory) {
            return result;
        }
        const int left = std::clamp(
            static_cast<int>(std::round(m_selection.left)), 0, m_desktopWidth);
        const int top = std::clamp(
            static_cast<int>(std::round(m_selection.top)), 0, m_desktopHeight);
        const int right =
            std::clamp(static_cast<int>(std::round(m_selection.right)), left,
                       m_desktopWidth);
        const int bottom =
            std::clamp(static_cast<int>(std::round(m_selection.bottom)), top,
                       m_desktopHeight);
        const int width = right - left;
        const int height = bottom - top;
        if (width <= 0 || height <= 0) {
            return result;
        }
        if (m_annotations.empty()) {
            return cropImage(m_request.desktop, left, top, width, height);
        }

        const D2D1_RENDER_TARGET_PROPERTIES properties =
            D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                  D2D1_ALPHA_MODE_IGNORE),
                96.0f, 96.0f);
        ComPtr<ID2D1DCRenderTarget> target;
        if (FAILED(m_factory->CreateDCRenderTarget(&properties, &target)) ||
            !target)
        {
            return result;
        }
        DibSection dib;
        if (!dib.create(width, height)) {
            return result;
        }
        RECT rect{0, 0, width, height};
        if (FAILED(target->BindDC(dib.dc, &rect))) {
            return result;
        }
        ComPtr<ID2D1SolidColorBrush> brush;
        if (FAILED(target->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1),
                                                 &brush)) ||
            !brush)
        {
            return result;
        }
        target->SetDpi(96.0f, 96.0f);
        target->BeginDraw();
        target->SetTransform(D2D1::Matrix3x2F::Identity());
        target->DrawBitmap(
            m_snapshot.Get(),
            D2D1::RectF(0, 0, static_cast<float>(width),
                        static_cast<float>(height)),
            1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
            D2D1::RectF(static_cast<float>(left), static_cast<float>(top),
                        static_cast<float>(right), static_cast<float>(bottom)));
        for (const auto &annotation : m_annotations) {
            drawAnnotation(target.Get(), brush.Get(), m_dwrite.Get(),
                           annotation,
                           D2D1::Point2F(static_cast<float>(-left),
                                         static_cast<float>(-top)));
        }
        target->EndDraw();

        result.width = width;
        result.height = height;
        result.stride = width * 4;
        result.pixels.resize(static_cast<std::size_t>(result.stride) * height);
        const auto *source = static_cast<const std::uint8_t *>(dib.bits);
        for (int row = 0; row < height; ++row) {
            std::memcpy(result.pixels.data() +
                            static_cast<std::size_t>(row) * result.stride,
                        source + static_cast<std::size_t>(row) * result.stride,
                        static_cast<std::size_t>(result.stride));
        }
        for (std::size_t i = 3; i < result.pixels.size(); i += 4) {
            result.pixels[i] = 255;
        }
        return result;
    }

    void copySelection()
    {
        auto image = renderSelectionImage();
        if (image.empty()) {
            setStatus(tr(L"没有可复制的区域", L"No selection to copy"), true);
            return;
        }
        if (auto copied = setClipboardImage(image); !copied) {
            setStatus(tr(L"复制失败：", L"Copy failed: ") +
                          utf8ToWide(copied.error()),
                      true);
            return;
        }
        if (m_request.notify) {
            m_request.notify(isChinese() ? "截图已复制到剪贴板"
                                         : "Screenshot copied to clipboard",
                             false);
        }
        hideOverlay();
    }

    void saveSelection()
    {
        auto image = renderSelectionImage();
        if (image.empty()) {
            setStatus(tr(L"没有可保存的区域", L"No selection to save"), true);
            return;
        }
        auto saved = saveScreenshotPng(image);
        if (!saved) {
            setStatus(tr(L"保存失败：", L"Save failed: ") +
                          utf8ToWide(saved.error()),
                      true);
            return;
        }
        std::string path = wideToUtf8(saved->wstring());
        if (m_request.notify) {
            m_request.notify(
                (isChinese() ? "截图已保存：" : "Screenshot saved: ") + path,
                false);
        }
        hideOverlay();
    }

    void askAi()
    {
        auto image = renderSelectionImage();
        if (image.empty()) {
            setStatus(tr(L"没有可提问的区域", L"No selection to ask about"),
                      true);
            return;
        }
        auto png = encodePng(image);
        if (!png) {
            setStatus(tr(L"编码失败：", L"Encode failed: ") +
                          utf8ToWide(png.error()),
                      true);
            return;
        }
        if (!m_request.askAi) {
            setStatus(tr(L"AI 提问不可用", L"AI query is unavailable"), true);
            return;
        }
        m_request.askAi(base64Encode(png->data(), png->size()));
        hideOverlay();
    }

    void executeButton(int id)
    {
        switch (static_cast<ButtonId>(id)) {
        case ButtonId::Select:
            m_tool = ButtonId::Select;
            if (m_ocrActive) {
                clearOcrViewsOnly();
            }
            break;
        case ButtonId::Rectangle:
            m_tool = ButtonId::Rectangle;
            clearOcrViewsOnly();
            break;
        case ButtonId::Arrow:
            m_tool = ButtonId::Arrow;
            clearOcrViewsOnly();
            break;
        case ButtonId::Text:
            m_tool = ButtonId::Text;
            clearOcrViewsOnly();
            break;
        case ButtonId::Undo:
            if (!m_annotations.empty()) {
                m_annotations.pop_back();
            }
            clearOcrViewsOnly();
            break;
        case ButtonId::Ocr:
            if (m_ocrActive) {
                copyOcrText();
                return;
            }
            if (m_ocrBusy) {
                return;
            }
            startOcr();
            break;
        case ButtonId::AskAi:
            askAi();
            return;
        case ButtonId::Copy:
            copySelection();
            return;
        case ButtonId::Save:
            saveSelection();
            return;
        case ButtonId::Close:
            hideOverlay();
            return;
        }
        if (m_hwnd) {
            InvalidateRect(m_hwnd, nullptr, FALSE);
        }
    }

    // ---- painting ----

    void paintSelectionChrome()
    {
        if (!m_hasSelection) {
            return;
        }
        const D2D1_RECT_F border = m_selection;
        if (!m_brush) {
            return;
        }
        m_brush->SetColor(D2D1::ColorF(0.15f, 0.45f, 1.0f, 1.0f));
        m_renderTarget->DrawRectangle(border, m_brush.Get(), 2.0f);
        for (int i = 0; i < 8; ++i) {
            const D2D1_POINT_2F p = handlePoint(i);
            const D2D1_RECT_F handle =
                D2D1::RectF(p.x - 4.0f, p.y - 4.0f, p.x + 4.0f, p.y + 4.0f);
            fillRect(handle, D2D1::ColorF(1, 1, 1, 1));
            m_brush->SetColor(D2D1::ColorF(0.15f, 0.45f, 1.0f, 1.0f));
            m_renderTarget->DrawRectangle(handle, m_brush.Get(), 1.0f);
        }
        const int width =
            static_cast<int>(std::round(m_selection.right - m_selection.left));
        const int height =
            static_cast<int>(std::round(m_selection.bottom - m_selection.top));
        const std::wstring label =
            std::to_wstring(width) + L" × " + std::to_wstring(height);
        const float labelWidth = std::max(
            64.0f, std::ceil(measureText(m_smallFormat.Get(), label)) + 16.0f);
        float labelY = m_selection.top - 26.0f;
        if (labelY < 4.0f) {
            labelY = m_selection.top + 4.0f;
        }
        const float labelX =
            std::clamp(m_selection.left, 4.0f,
                       std::max(4.0f, static_cast<float>(m_desktopWidth) -
                                          labelWidth - 4.0f));
        const D2D1_RECT_F labelRect =
            D2D1::RectF(labelX, labelY, labelX + labelWidth, labelY + 22.0f);
        fillRoundedRect(labelRect, 4.0f,
                        D2D1::ColorF(0.08f, 0.08f, 0.1f, 0.88f));
        drawTextLine(m_smallFormat.Get(), label, labelRect,
                     D2D1::ColorF(1, 1, 1, 1), DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    void paintToolbar()
    {
        if (!m_hasSelection || m_buttons.empty()) {
            return;
        }
        fillRoundedRect(m_toolbarRect, 8.0f,
                        D2D1::ColorF(0.11f, 0.11f, 0.13f, 0.94f));
        for (std::size_t i = 0; i < m_buttons.size(); ++i) {
            const auto &button = m_buttons[i];
            const bool hovered = static_cast<int>(i) == m_hoveredButton ||
                                 button.id == m_pressedButton;
            if (button.active) {
                fillRoundedRect(button.rect, 5.0f,
                                D2D1::ColorF(0.15f, 0.42f, 0.9f, 0.95f));
            }
            else if (hovered) {
                fillRoundedRect(button.rect, 5.0f,
                                D2D1::ColorF(0.3f, 0.3f, 0.33f, 0.95f));
            }
            drawTextLine(m_uiFormat.Get(), button.label, button.rect,
                         D2D1::ColorF(1, 1, 1, 1),
                         DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        if (!m_status.empty()) {
            const float width =
                std::ceil(measureText(m_uiFormat.Get(), m_status)) + 24.0f;
            const float x =
                std::clamp(m_selection.left, 4.0f,
                           std::max(4.0f, static_cast<float>(m_desktopWidth) -
                                              width - 4.0f));
            float y = m_selection.top - 34.0f;
            if (y < 4.0f) {
                y = m_selection.top + 30.0f;
            }
            const D2D1_RECT_F statusRect =
                D2D1::RectF(x, y, x + width, y + 26.0f);
            fillRoundedRect(statusRect, 5.0f,
                            m_statusError
                                ? D2D1::ColorF(0.55f, 0.12f, 0.14f, 0.94f)
                                : D2D1::ColorF(0.12f, 0.36f, 0.2f, 0.94f));
            drawTextLine(m_uiFormat.Get(), m_status, statusRect,
                         D2D1::ColorF(1, 1, 1, 1),
                         DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }

    void paintOcrViews()
    {
        if (!m_ocrActive || m_ocrViews.empty()) {
            return;
        }
        for (std::size_t i = 0; i < m_ocrViews.size(); ++i) {
            const auto &view = m_ocrViews[i];
            const D2D1_RECT_F box = D2D1::RectF(
                view.box.left - 2.0f, view.box.top - 2.0f,
                std::max(view.box.right + 18.0f, view.box.left + 20.0f),
                view.box.bottom + 4.0f);
            fillRoundedRect(box, 4.0f, D2D1::ColorF(0.1f, 0.35f, 0.82f, 0.9f));
            if (static_cast<int>(i) == m_ocrSelectedRegion && view.layout &&
                m_ocrSelectionAnchor != m_ocrSelectionCurrent)
            {
                const UINT32 start =
                    std::min(m_ocrSelectionAnchor, m_ocrSelectionCurrent);
                const UINT32 length =
                    std::max(m_ocrSelectionAnchor, m_ocrSelectionCurrent) -
                    start;
                UINT32 count = 0;
                view.layout->HitTestTextRange(start, length, 0, 0, nullptr, 0,
                                              &count);
                if (count > 0) {
                    std::vector<DWRITE_HIT_TEST_METRICS> metrics(count);
                    UINT32 actual = 0;
                    view.layout->HitTestTextRange(
                        start, length, 0, 0, metrics.data(), count, &actual);
                    for (UINT32 index = 0; index < actual; ++index) {
                        const auto &m = metrics[index];
                        fillRect(D2D1::RectF(view.box.left + m.left,
                                             view.box.top + m.top,
                                             view.box.left + m.left + m.width,
                                             view.box.top + m.top + m.height),
                                 D2D1::ColorF(1.0f, 0.82f, 0.15f, 0.65f));
                    }
                }
            }
            if (view.layout && m_brush) {
                m_brush->SetColor(D2D1::ColorF(1, 1, 1, 1));
                m_renderTarget->DrawTextLayout(
                    D2D1::Point2F(view.box.left, view.box.top),
                    view.layout.Get(), m_brush.Get(),
                    D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        }
    }

    void paint(HDC hdc)
    {
        (void)hdc;
        if (!m_showing) {
            return;
        }
        ensureGraphics();
        if (!m_renderTarget || !m_snapshot) {
            return;
        }
        layoutToolbar();
        m_renderTarget->BeginDraw();
        m_renderTarget->SetTransform(D2D1::Matrix3x2F::Identity());
        m_renderTarget->Clear(D2D1::ColorF(0, 0, 0, 1));
        const float screenWidth = static_cast<float>(m_desktopWidth);
        const float screenHeight = static_cast<float>(m_desktopHeight);
        m_renderTarget->DrawBitmap(
            m_snapshot.Get(), D2D1::RectF(0, 0, screenWidth, screenHeight),
            1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);

        const D2D1_COLOR_F mask = D2D1::ColorF(0, 0, 0, 0.45f);
        if (!m_hasSelection) {
            fillRect(D2D1::RectF(0, 0, screenWidth, screenHeight), mask);
        }
        else {
            fillRect(D2D1::RectF(0, 0, screenWidth, m_selection.top), mask);
            fillRect(
                D2D1::RectF(0, m_selection.bottom, screenWidth, screenHeight),
                mask);
            fillRect(D2D1::RectF(0, m_selection.top, m_selection.left,
                                 m_selection.bottom),
                     mask);
            fillRect(D2D1::RectF(m_selection.right, m_selection.top,
                                 screenWidth, m_selection.bottom),
                     mask);
            m_renderTarget->PushAxisAlignedClip(m_selection,
                                                D2D1_ANTIALIAS_MODE_ALIASED);
            for (const auto &annotation : m_annotations) {
                drawAnnotation(m_renderTarget.Get(), m_brush.Get(),
                               m_dwrite.Get(), annotation, D2D1::Point2F(0, 0));
            }
            if (m_dragMode == DragMode::Annotate) {
                Annotation preview;
                preview.kind = m_tool == ButtonId::Rectangle
                                   ? Annotation::Kind::Rectangle
                                   : Annotation::Kind::Arrow;
                preview.x1 = m_dragStart.x;
                preview.y1 = m_dragStart.y;
                preview.x2 = m_dragCurrent.x;
                preview.y2 = m_dragCurrent.y;
                drawAnnotation(m_renderTarget.Get(), m_brush.Get(),
                               m_dwrite.Get(), preview, D2D1::Point2F(0, 0));
            }
            if (m_dragMode == DragMode::OcrSelect && !m_ocrViews.empty()) {
                paintOcrViews();
            }
            else {
                paintOcrViews();
            }
            m_renderTarget->PopAxisAlignedClip();
        }

        paintSelectionChrome();

        if (!m_hasSelection) {
            const std::wstring hint =
                tr(L"按住鼠标左键拖拽选择截图区域 · Esc 取消",
                   L"Drag to select a screenshot area · Esc to cancel");
            const float width =
                std::ceil(measureText(m_uiFormat.Get(), hint)) + 36.0f;
            const float x = (screenWidth - width) / 2.0f;
            const float y = screenHeight / 2.0f - 22.0f;
            const D2D1_RECT_F hintRect =
                D2D1::RectF(x, y, x + width, y + 44.0f);
            fillRoundedRect(hintRect, 10.0f,
                            D2D1::ColorF(0.08f, 0.08f, 0.1f, 0.9f));
            drawTextLine(m_uiFormat.Get(), hint, hintRect,
                         D2D1::ColorF(1, 1, 1, 1),
                         DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        else {
            if (m_ocrBusy) {
                const std::wstring busy =
                    tr(L"正在识别文字...", L"Running OCR...");
                const float width =
                    std::ceil(measureText(m_uiFormat.Get(), busy)) + 28.0f;
                const float x =
                    std::clamp(m_selection.left, 4.0f,
                               std::max(4.0f, screenWidth - width - 4.0f));
                float y = m_selection.top - 34.0f;
                if (y < 4.0f) {
                    y = m_selection.top + 30.0f;
                }
                const D2D1_RECT_F busyRect =
                    D2D1::RectF(x, y, x + width, y + 26.0f);
                fillRoundedRect(busyRect, 5.0f,
                                D2D1::ColorF(0.1f, 0.35f, 0.82f, 0.94f));
                drawTextLine(m_uiFormat.Get(), busy, busyRect,
                             D2D1::ColorF(1, 1, 1, 1),
                             DWRITE_TEXT_ALIGNMENT_CENTER);
            }
            paintToolbar();
        }
        const HRESULT hr = m_renderTarget->EndDraw();
        if (hr == D2DERR_RECREATE_TARGET) {
            discardGraphics();
        }
    }

    // ---- input ----

    void onMouseDown(float x, float y)
    {
        if (m_editHwnd) {
            commitTextEdit();
            return;
        }
        if (m_buttons.empty()) {
            ensureGraphics();
            layoutToolbar();
        }
        const int button = hitButton(x, y);
        if (button >= 0) {
            m_pressedButton = button;
            SetCapture(m_hwnd);
            InvalidateRect(m_hwnd, nullptr, FALSE);
            return;
        }
        if (!m_buttons.empty() && x >= m_toolbarRect.left &&
            x <= m_toolbarRect.right && y >= m_toolbarRect.top &&
            y <= m_toolbarRect.bottom)
        {
            return;
        }
        m_dragStart = D2D1::Point2F(x, y);
        m_dragCurrent = m_dragStart;

        if (!m_hasSelection) {
            clearSelectionContent();
            m_tool = ButtonId::Select;
            m_dragMode = DragMode::NewSelection;
            SetCapture(m_hwnd);
            InvalidateRect(m_hwnd, nullptr, FALSE);
            return;
        }
        if (m_tool == ButtonId::Select && !pointInSelection(x, y)) {
            if (m_ocrActive || m_ocrBusy) {
                clearOcrViewsOnly();
            }
            m_hasSelection = false;
            m_selection = {};
            clearSelectionContent();
            m_dragMode = DragMode::NewSelection;
            SetCapture(m_hwnd);
            InvalidateRect(m_hwnd, nullptr, FALSE);
            return;
        }
        if (m_ocrActive) {
            const int region = ocrRegionAt(x, y);
            if (region >= 0) {
                m_ocrSelectedRegion = region;
                m_ocrSelectionAnchor = hitTestOcr(
                    m_ocrViews[static_cast<std::size_t>(region)], x, y);
                m_ocrSelectionCurrent = m_ocrSelectionAnchor;
                m_dragMode = DragMode::OcrSelect;
                SetCapture(m_hwnd);
                InvalidateRect(m_hwnd, nullptr, FALSE);
            }
            return;
        }
        switch (m_tool) {
        case ButtonId::Select: {
            const int handle = hitHandle(x, y);
            if (handle >= 0) {
                clearOcrViewsOnly();
                m_resizeHandle = handle;
                m_dragStartSelection = m_selection;
                m_dragMode = DragMode::ResizeSelection;
                SetCapture(m_hwnd);
            }
            else if (pointInSelection(x, y)) {
                clearOcrViewsOnly();
                m_dragStartSelection = m_selection;
                m_dragStart = D2D1::Point2F(x, y);
                m_dragMode = DragMode::MoveSelection;
                SetCapture(m_hwnd);
            }
            else {
                clearSelectionContent();
                m_hasSelection = false;
                m_selection = {};
                m_dragMode = DragMode::NewSelection;
                SetCapture(m_hwnd);
            }
            break;
        }
        case ButtonId::Rectangle:
        case ButtonId::Arrow:
            if (pointInSelection(x, y)) {
                m_dragStart = D2D1::Point2F(x, y);
                m_dragCurrent = m_dragStart;
                m_dragMode = DragMode::Annotate;
                SetCapture(m_hwnd);
            }
            break;
        case ButtonId::Text:
            openTextEdit(x, y);
            return;
        default:
            break;
        }
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }

    void onMouseMove(float x, float y)
    {
        m_mouse = D2D1::Point2F(x, y);
        if (!m_buttons.empty()) {
            const int hovered = hitButton(x, y);
            if (hovered != m_hoveredButton) {
                m_hoveredButton = hovered;
                InvalidateRect(m_hwnd, nullptr, FALSE);
            }
        }
        if (m_dragMode == DragMode::None) {
            return;
        }
        m_dragCurrent = D2D1::Point2F(x, y);
        switch (m_dragMode) {
        case DragMode::NewSelection:
            setSelection(m_dragStart.x, m_dragStart.y, x, y);
            break;
        case DragMode::MoveSelection: {
            const float dx = x - m_dragStart.x;
            const float dy = y - m_dragStart.y;
            const float width =
                m_dragStartSelection.right - m_dragStartSelection.left;
            const float height =
                m_dragStartSelection.bottom - m_dragStartSelection.top;
            const float left = std::clamp(
                m_dragStartSelection.left + dx, 0.0f,
                std::max(0.0f, static_cast<float>(m_desktopWidth) - width));
            const float top = std::clamp(
                m_dragStartSelection.top + dy, 0.0f,
                std::max(0.0f, static_cast<float>(m_desktopHeight) - height));
            m_selection = D2D1::RectF(left, top, left + width, top + height);
            break;
        }
        case DragMode::ResizeSelection: {
            D2D1_RECT_F rect = m_dragStartSelection;
            const int h = m_resizeHandle;
            const float cx =
                std::clamp(x, 0.0f, static_cast<float>(m_desktopWidth));
            const float cy =
                std::clamp(y, 0.0f, static_cast<float>(m_desktopHeight));
            if (h == 0 || h == 6 || h == 7) {
                rect.left = std::min(cx, rect.right - 1.0f);
            }
            if (h == 2 || h == 3 || h == 4) {
                rect.right = std::max(cx, rect.left + 1.0f);
            }
            if (h == 0 || h == 1 || h == 2) {
                rect.top = std::min(cy, rect.bottom - 1.0f);
            }
            if (h == 4 || h == 5 || h == 6) {
                rect.bottom = std::max(cy, rect.top + 1.0f);
            }
            m_selection = clampRect(rect, static_cast<float>(m_desktopWidth),
                                    static_cast<float>(m_desktopHeight));
            break;
        }
        case DragMode::Annotate: {
            const float cx = std::clamp(x, m_selection.left, m_selection.right);
            const float cy = std::clamp(y, m_selection.top, m_selection.bottom);
            m_dragCurrent = D2D1::Point2F(cx, cy);
            break;
        }
        case DragMode::OcrSelect:
            if (m_ocrSelectedRegion >= 0 &&
                m_ocrSelectedRegion < static_cast<int>(m_ocrViews.size()))
            {
                m_ocrSelectionCurrent = hitTestOcr(
                    m_ocrViews[static_cast<std::size_t>(m_ocrSelectedRegion)],
                    x, y);
            }
            break;
        case DragMode::None:
            break;
        }
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }

    void onMouseUp(float x, float y)
    {
        if (m_pressedButton >= 0) {
            const int pressed = m_pressedButton;
            m_pressedButton = -1;
            if (GetCapture() == m_hwnd) {
                ReleaseCapture();
            }
            if (hitButton(x, y) == pressed) {
                executeButton(pressed);
            }
            InvalidateRect(m_hwnd, nullptr, FALSE);
            return;
        }
        if (m_dragMode == DragMode::None) {
            return;
        }
        const DragMode mode = m_dragMode;
        m_dragMode = DragMode::None;
        if (GetCapture() == m_hwnd) {
            ReleaseCapture();
        }
        switch (mode) {
        case DragMode::NewSelection:
            setSelection(m_dragStart.x, m_dragStart.y, x, y);
            if (!m_hasSelection) {
                clearSelectionContent();
            }
            else {
                m_tool = ButtonId::Select;
            }
            break;
        case DragMode::MoveSelection:
        case DragMode::ResizeSelection:
            break;
        case DragMode::Annotate: {
            const float x1 = m_dragStart.x;
            const float y1 = m_dragStart.y;
            const float x2 = m_dragCurrent.x;
            const float y2 = m_dragCurrent.y;
            const bool isRect = m_tool == ButtonId::Rectangle;
            const bool largeEnough =
                isRect
                    ? (std::abs(x2 - x1) >= 3.0f && std::abs(y2 - y1) >= 3.0f)
                    : (std::hypot(x2 - x1, y2 - y1) >= 4.0f);
            if (largeEnough) {
                Annotation annotation;
                annotation.kind = isRect ? Annotation::Kind::Rectangle
                                         : Annotation::Kind::Arrow;
                annotation.x1 = x1;
                annotation.y1 = y1;
                annotation.x2 = x2;
                annotation.y2 = y2;
                m_annotations.push_back(std::move(annotation));
            }
            break;
        }
        case DragMode::OcrSelect:
            break;
        case DragMode::None:
            break;
        }
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }

    void onKeyDown(WPARAM key)
    {
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if (key == VK_ESCAPE) {
            hideOverlay();
            return;
        }
        if (key == VK_RETURN) {
            if (m_ocrActive && !selectedOcrText().empty()) {
                copyOcrText();
            }
            else if (m_hasSelection) {
                copySelection();
            }
            return;
        }
        if (ctrl && key == 'Z') {
            if (!m_annotations.empty()) {
                m_annotations.pop_back();
                clearOcrViewsOnly();
                InvalidateRect(m_hwnd, nullptr, FALSE);
            }
            return;
        }
        if (ctrl && key == 'C') {
            if (m_ocrActive) {
                copyOcrText();
            }
            else if (m_hasSelection) {
                copySelection();
            }
            return;
        }
    }

    void updateCursor(float x, float y)
    {
        if (m_buttons.empty()) {
            ensureGraphics();
            layoutToolbar();
        }
        if (m_pressedButton >= 0 || hitButton(x, y) >= 0) {
            SetCursor(
                LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)));
            return;
        }
        if (!m_hasSelection) {
            SetCursor(
                LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_CROSS)));
            return;
        }
        if (m_ocrActive) {
            SetCursor(LoadCursorW(
                nullptr, reinterpret_cast<LPCWSTR>(
                             ocrRegionAt(x, y) >= 0 ? IDC_IBEAM : IDC_ARROW)));
            return;
        }
        if (m_tool == ButtonId::Text && pointInSelection(x, y)) {
            SetCursor(
                LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_IBEAM)));
            return;
        }
        if (m_tool == ButtonId::Select) {
            const int handle = hitHandle(x, y);
            if (handle >= 0) {
                const bool diagonal =
                    handle == 0 || handle == 2 || handle == 4 || handle == 6;
                if (handle == 0 || handle == 4) {
                    SetCursor(LoadCursorW(
                        nullptr, reinterpret_cast<LPCWSTR>(
                                     diagonal ? IDC_SIZENWSE : IDC_SIZEALL)));
                }
                else if (handle == 2 || handle == 6) {
                    SetCursor(LoadCursorW(
                        nullptr, reinterpret_cast<LPCWSTR>(
                                     diagonal ? IDC_SIZENESW : IDC_SIZEALL)));
                }
                else {
                    SetCursor(LoadCursorW(
                        nullptr,
                        reinterpret_cast<LPCWSTR>((handle == 1 || handle == 5)
                                                      ? IDC_SIZENS
                                                      : IDC_SIZEWE)));
                }
                return;
            }
            if (pointInSelection(x, y)) {
                SetCursor(LoadCursorW(nullptr,
                                      reinterpret_cast<LPCWSTR>(IDC_SIZEALL)));
                return;
            }
        }
        SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_CROSS)));
    }

    LRESULT handleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEACTIVATE:
            return MA_ACTIVATE;
        case kMsgShow:
            onShow();
            return 0;
        case kMsgCancel:
            hideOverlay();
            return 0;
        case kMsgOcrDone:
            onOcrDone(static_cast<int>(wParam));
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            paint(hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_SIZE: {
            if (m_renderTarget) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                m_renderTarget->Resize(D2D1::SizeU(
                    static_cast<UINT32>(std::max(0L, rc.right - rc.left)),
                    static_cast<UINT32>(std::max(0L, rc.bottom - rc.top))));
            }
            return 0;
        }
        case WM_TIMER:
            if (wParam == kTimerStatus) {
                KillTimer(hwnd, kTimerStatus);
                clearStatus();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_SETCURSOR: {
            if (LOWORD(lParam) == HTCLIENT) {
                POINT point{};
                GetCursorPos(&point);
                ScreenToClient(hwnd, &point);
                updateCursor(static_cast<float>(point.x),
                             static_cast<float>(point.y));
                return TRUE;
            }
            break;
        }
        case WM_CTLCOLOREDIT: {
            HDC dc = reinterpret_cast<HDC>(wParam);
            SetTextColor(dc, RGB(255, 255, 255));
            SetBkColor(dc, RGB(35, 35, 38));
            return reinterpret_cast<LRESULT>(m_editBrush);
        }
        case WM_LBUTTONDOWN:
            onMouseDown(static_cast<float>(GET_X_LPARAM(lParam)),
                        static_cast<float>(GET_Y_LPARAM(lParam)));
            return 0;
        case WM_MOUSEMOVE:
            onMouseMove(static_cast<float>(GET_X_LPARAM(lParam)),
                        static_cast<float>(GET_Y_LPARAM(lParam)));
            return 0;
        case WM_LBUTTONUP:
            onMouseUp(static_cast<float>(GET_X_LPARAM(lParam)),
                      static_cast<float>(GET_Y_LPARAM(lParam)));
            return 0;
        case WM_RBUTTONDOWN:
            if (m_editHwnd) {
                cancelTextEdit();
            }
            else {
                hideOverlay();
            }
            return 0;
        case WM_KEYDOWN:
            onKeyDown(wParam);
            return 0;
        case WM_CAPTURECHANGED:
            if (m_dragMode != DragMode::None && m_pressedButton < 0) {
                // Capture was lost (for example alt-tab): keep current state
                // but stop dragging.
                m_dragMode = DragMode::None;
            }
            m_pressedButton = -1;
            return 0;
        case WM_CLOSE:
            hideOverlay();
            if (m_ocrThread.joinable()) {
                m_ocrThread.join();
            }
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY: {
            std::lock_guard lock(m_mutex);
            m_hwnd = nullptr;
        }
            PostQuitMessage(0);
            return 0;
        default:
            break;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    // Thread-shared state.
    std::mutex m_mutex;
    HWND m_hwnd = nullptr;
    std::optional<ScreenshotRequest> m_pendingRequest;
    bool m_stopping = false;
    bool m_readySet = false;
    bool m_ready = false;
    std::thread m_thread;

    // UI-thread state.
    ScreenshotRequest m_request;
    bool m_showing = false;
    int m_desktopWidth = 0;
    int m_desktopHeight = 0;
    ComPtr<ID2D1Factory> m_factory;
    ComPtr<IDWriteFactory> m_dwrite;
    ComPtr<ID2D1HwndRenderTarget> m_renderTarget;
    ComPtr<ID2D1Bitmap> m_snapshot;
    ComPtr<ID2D1SolidColorBrush> m_brush;
    ComPtr<IDWriteTextFormat> m_uiFormat;
    ComPtr<IDWriteTextFormat> m_smallFormat;

    bool m_hasSelection = false;
    D2D1_RECT_F m_selection{};
    D2D1_RECT_F m_dragStartSelection{};
    D2D1_POINT_2F m_mouse{};
    D2D1_POINT_2F m_dragStart{};
    D2D1_POINT_2F m_dragCurrent{};
    DragMode m_dragMode = DragMode::None;
    int m_resizeHandle = -1;
    ButtonId m_tool = ButtonId::Select;
    std::vector<Annotation> m_annotations;
    std::vector<ToolButton> m_buttons;
    D2D1_RECT_F m_toolbarRect{};
    int m_hoveredButton = -1;
    int m_pressedButton = -1;
    std::wstring m_status;
    bool m_statusError = false;

    HWND m_editHwnd = nullptr;
    HFONT m_editFont = nullptr;
    WNDPROC m_editPreviousProc = nullptr;
    HBRUSH m_editBrush = nullptr;
    float m_editX = 0;
    float m_editY = 0;

    // OCR state.
    bool m_ocrActive = false;
    bool m_ocrBusy = false;
    int m_ocrEpoch = 0;
    std::mutex m_ocrMutex;
    std::optional<OcrOutcome> m_ocrOutcome;
    std::thread m_ocrThread;
    std::vector<OcrRegionView> m_ocrViews;
    std::string m_ocrResultText;
    int m_ocrSelectedRegion = -1;
    UINT32 m_ocrSelectionAnchor = 0;
    UINT32 m_ocrSelectionCurrent = 0;
};
} // namespace

std::unique_ptr<ScreenshotOverlay> createScreenshotOverlay()
{
    auto overlay = std::make_unique<Win32ScreenshotOverlay>();
    return overlay;
}
} // namespace zenny::core
