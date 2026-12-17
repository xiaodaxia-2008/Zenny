#include "../screenshot.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <imm.h>
#include <windows.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <future>
#include <limits>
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
constexpr UINT_PTR kTimerCaret = 11;
constexpr wchar_t kClassName[] = L"ZennyScreenshotOverlayClass";

D2D1_RECT_F normalizeRect(float x1, float y1, float x2, float y2)
{
    return D2D1::RectF(std::min(x1, x2), std::min(y1, y2), std::max(x1, x2),
                       std::max(y1, y2));
}

float pointSegmentDistance(float px, float py, float x1, float y1, float x2,
                           float y2)
{
    const float dx = x2 - x1;
    const float dy = y2 - y1;
    const float lengthSquared = dx * dx + dy * dy;
    float t = 0.0f;
    if (lengthSquared > 0.0001f) {
        t = std::clamp(((px - x1) * dx + (py - y1) * dy) / lengthSquared, 0.0f,
                       1.0f);
    }
    const float cx = x1 + t * dx;
    const float cy = y1 + t * dy;
    return std::hypot(px - cx, py - cy);
}

const std::vector<D2D1_COLOR_F> &paletteColors()
{
    static const std::vector<D2D1_COLOR_F> colors = {
        D2D1::ColorF(1.0f, 0.23f, 0.19f, 1.0f),
        D2D1::ColorF(1.0f, 0.58f, 0.0f, 1.0f),
        D2D1::ColorF(1.0f, 0.84f, 0.0f, 1.0f),
        D2D1::ColorF(0.20f, 0.80f, 0.35f, 1.0f),
        D2D1::ColorF(0.10f, 0.75f, 0.80f, 1.0f),
        D2D1::ColorF(0.15f, 0.45f, 1.0f, 1.0f),
        D2D1::ColorF(0.65f, 0.35f, 0.95f, 1.0f),
        D2D1::ColorF(1.0f, 0.40f, 0.70f, 1.0f),
        D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f),
        D2D1::ColorF(0.05f, 0.05f, 0.05f, 1.0f),
    };
    return colors;
}

struct PaletteSwatch
{
    D2D1_RECT_F rect{};
    D2D1_COLOR_F color{};
};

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
        Ellipse,
        Diamond,
        Arrow,
        Star,
        Heart,
        Triangle,
        Line,
        Text,
    };

    Kind kind = Kind::Rectangle;
    float x1 = 0;
    float y1 = 0;
    float x2 = 0;
    float y2 = 0;
    std::string text;
    float fontSize = 20.0f;
    D2D1_COLOR_F color = D2D1::ColorF(1.0f, 0.23f, 0.19f, 1.0f);
};

struct ShapeDef
{
    Annotation::Kind kind;
    const wchar_t *zh;
    const wchar_t *en;
};

const std::vector<ShapeDef> &shapeDefs()
{
    static const std::vector<ShapeDef> defs = {
        {Annotation::Kind::Rectangle, L"矩形", L"Rectangle"},
        {Annotation::Kind::Ellipse, L"椭圆", L"Ellipse"},
        {Annotation::Kind::Diamond, L"菱形", L"Diamond"},
        {Annotation::Kind::Arrow, L"箭头", L"Arrow"},
        {Annotation::Kind::Star, L"五角星", L"Star"},
        {Annotation::Kind::Heart, L"心形", L"Heart"},
        {Annotation::Kind::Triangle, L"三角形", L"Triangle"},
        {Annotation::Kind::Line, L"直线", L"Line"},
    };
    return defs;
}

const ShapeDef &shapeDefFor(Annotation::Kind kind)
{
    for (const auto &def : shapeDefs()) {
        if (def.kind == kind) {
            return def;
        }
    }
    return shapeDefs().front();
}

bool isLineLike(Annotation::Kind kind)
{
    return kind == Annotation::Kind::Arrow || kind == Annotation::Kind::Line;
}

struct ShapeMenuItem
{
    Annotation::Kind kind = Annotation::Kind::Rectangle;
    std::wstring label;
    D2D1_RECT_F rect{};
    bool active = false;
};

struct RecordMenuItem
{
    RecordingFormat format = RecordingFormat::Gif;
    std::wstring label;
    D2D1_RECT_F rect{};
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
    float layoutWidth = 0.0f;
    float layoutHeight = 0.0f;
    float scaleX = 1.0f;
    float scaleY = 1.0f;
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
        MoveAnnotation,
        ResizeAnnotation,
        OcrSelect,
    };

    enum class ButtonId
    {
        Select,
        Shape,
        Text,
        Record,
        Color,
        Undo,
        Delete,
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
        if (self &&
            (msg == WM_IME_COMPOSITION || msg == WM_IME_STARTCOMPOSITION ||
             msg == WM_IME_ENDCOMPOSITION || msg == WM_IME_CHAR))
        {
            const LRESULT result =
                self->m_editPreviousProc
                    ? CallWindowProcW(self->m_editPreviousProc, hwnd, msg,
                                      wParam, lParam)
                    : DefWindowProcW(hwnd, msg, wParam, lParam);
            InvalidateRect(GetParent(hwnd), nullptr, FALSE);
            return result;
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
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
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
        m_selectedAnnotation = -1;
        m_movingAnnotation = -1;
        m_resizeAnnotationHandle = -1;
        m_annotationColor = D2D1::ColorF(1.0f, 0.23f, 0.19f, 1.0f);
        m_shapeKind = Annotation::Kind::Rectangle;
        m_shapeMenuOpen = false;
        m_shapeMenu.clear();
        m_shapeMenuRect = {};
        m_hoveredShapeItem = -1;
        m_recordMenuOpen = false;
        m_recordMenu.clear();
        m_recordMenuRect = {};
        m_hoveredRecordItem = -1;
        m_paletteOpen = false;
        m_palette.clear();
        m_paletteRect = {};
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
        clearOcrSelection();
    }

    void clearOcrViewsOnly()
    {
        ++m_ocrEpoch;
        m_ocrActive = false;
        m_ocrBusy = false;
        m_ocrViews.clear();
        m_ocrResultText.clear();
        clearOcrSelection();
    }

    void clearOcrSelection()
    {
        m_ocrAnchorRegion = -1;
        m_ocrAnchorPos = 0;
        m_ocrFocusRegion = -1;
        m_ocrFocusPos = 0;
    }

    bool hasOcrSelection() const
    {
        return m_ocrAnchorRegion >= 0 && m_ocrFocusRegion >= 0 &&
               (m_ocrAnchorRegion != m_ocrFocusRegion ||
                m_ocrAnchorPos != m_ocrFocusPos);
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
        m_selectedAnnotation = -1;
        m_movingAnnotation = -1;
        m_resizeAnnotationHandle = -1;
        m_paletteOpen = false;
        m_shapeMenuOpen = false;
        m_recordMenuOpen = false;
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

    bool measureLayoutBounds(IDWriteTextLayout *layout, UINT32 length,
                             float &width, float &height)
    {
        width = 0.0f;
        height = 0.0f;
        if (!layout || length == 0) {
            return false;
        }
        layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        UINT32 count = 0;
        layout->HitTestTextRange(0, length, 0.0f, 0.0f, nullptr, 0, &count);
        if (count == 0) {
            return false;
        }
        std::vector<DWRITE_HIT_TEST_METRICS> metrics(count);
        UINT32 actual = 0;
        if (FAILED(layout->HitTestTextRange(0, length, 0.0f, 0.0f,
                                            metrics.data(), count, &actual)) ||
            actual == 0)
        {
            return false;
        }
        for (UINT32 i = 0; i < actual; ++i) {
            width = std::max(width, metrics[i].left + metrics[i].width);
            height = std::max(height, metrics[i].top + metrics[i].height);
        }
        return width > 0.0f && height > 0.0f;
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
        brush->SetColor(annotation.color);
        if (annotation.kind == Annotation::Kind::Text) {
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
            dwrite->CreateTextLayout(
                text.c_str(), static_cast<UINT32>(text.size()), format.Get(),
                3000.0f, annotation.fontSize * 2.5f, &layout);
            if (!layout) {
                return;
            }
            const D2D1_POINT_2F origin = D2D1::Point2F(
                annotation.x1 + offset.x, annotation.y1 + offset.y);
            brush->SetColor(annotation.color);
            target->DrawTextLayout(origin, layout.Get(), brush,
                                   D2D1_DRAW_TEXT_OPTIONS_CLIP);
            return;
        }

        const D2D1_POINT_2F start =
            D2D1::Point2F(annotation.x1 + offset.x, annotation.y1 + offset.y);
        const D2D1_POINT_2F end =
            D2D1::Point2F(annotation.x2 + offset.x, annotation.y2 + offset.y);
        if (annotation.kind == Annotation::Kind::Line) {
            target->DrawLine(start, end, brush, 3.0f);
            return;
        }
        if (annotation.kind == Annotation::Kind::Arrow) {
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

        const D2D1_RECT_F rect =
            normalizeRect(annotation.x1 + offset.x, annotation.y1 + offset.y,
                          annotation.x2 + offset.x, annotation.y2 + offset.y);
        const float left = rect.left;
        const float top = rect.top;
        const float right = rect.right;
        const float bottom = rect.bottom;
        const float centerX = (left + right) / 2.0f;
        const float centerY = (top + bottom) / 2.0f;
        const float width = right - left;
        const float height = bottom - top;

        if (annotation.kind == Annotation::Kind::Rectangle) {
            target->DrawRectangle(rect, brush, 3.0f);
            return;
        }
        if (annotation.kind == Annotation::Kind::Ellipse) {
            target->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(centerX, centerY),
                                              width / 2.0f, height / 2.0f),
                                brush, 3.0f);
            return;
        }

        const auto drawClosed = [&](const std::vector<D2D1_POINT_2F> &points) {
            if (points.size() < 2) {
                return;
            }
            for (std::size_t i = 0; i < points.size(); ++i) {
                target->DrawLine(points[i], points[(i + 1) % points.size()],
                                 brush, 3.0f);
            }
        };

        if (annotation.kind == Annotation::Kind::Diamond) {
            drawClosed(
                {D2D1::Point2F(centerX, top), D2D1::Point2F(right, centerY),
                 D2D1::Point2F(centerX, bottom), D2D1::Point2F(left, centerY)});
            return;
        }
        if (annotation.kind == Annotation::Kind::Triangle) {
            drawClosed({D2D1::Point2F(centerX, top),
                        D2D1::Point2F(right, bottom),
                        D2D1::Point2F(left, bottom)});
            return;
        }
        if (annotation.kind == Annotation::Kind::Star) {
            std::vector<D2D1_POINT_2F> points;
            points.reserve(10);
            for (int i = 0; i < 10; ++i) {
                const float angle =
                    -3.14159265358979323846f / 2.0f +
                    static_cast<float>(i) * 3.14159265358979323846f / 5.0f;
                const float radius = (i % 2 == 0) ? 1.0f : 0.45f;
                points.push_back(D2D1::Point2F(
                    centerX + std::cos(angle) * width * 0.5f * radius,
                    centerY + std::sin(angle) * height * 0.5f * radius));
            }
            drawClosed(points);
            return;
        }
        if (annotation.kind == Annotation::Kind::Heart) {
            constexpr int sampleCount = 64;

            struct RawPoint
            {
                float x;
                float y;
            };

            std::vector<RawPoint> raw;
            raw.reserve(sampleCount);
            float minX = 1.0e30f;
            float maxX = -1.0e30f;
            float minY = 1.0e30f;
            float maxY = -1.0e30f;
            for (int i = 0; i < sampleCount; ++i) {
                const float t = 2.0f * 3.14159265358979323846f *
                                static_cast<float>(i) /
                                static_cast<float>(sampleCount);
                const float sinT = std::sin(t);
                const float x = 16.0f * sinT * sinT * sinT;
                const float y =
                    -(13.0f * std::cos(t) - 5.0f * std::cos(2.0f * t) -
                      2.0f * std::cos(3.0f * t) - std::cos(4.0f * t));
                raw.push_back({x, y});
                minX = std::min(minX, x);
                maxX = std::max(maxX, x);
                minY = std::min(minY, y);
                maxY = std::max(maxY, y);
            }
            const float spanX = std::max(maxX - minX, 0.0001f);
            const float spanY = std::max(maxY - minY, 0.0001f);
            std::vector<D2D1_POINT_2F> points;
            points.reserve(sampleCount);
            for (const auto &p : raw) {
                points.push_back(
                    D2D1::Point2F(left + (p.x - minX) / spanX * width,
                                  top + (p.y - minY) / spanY * height));
            }
            drawClosed(points);
            return;
        }
    }

    float annotationTextWidth(const Annotation &annotation)
    {
        const std::wstring text = utf8ToWide(annotation.text);
        if (text.empty()) {
            return 0.0f;
        }
        auto format = createFormat(annotation.fontSize);
        if (!format) {
            return 0.0f;
        }
        return measureText(format.Get(), text);
    }

    D2D1_RECT_F annotationBounds(const Annotation &annotation)
    {
        if (annotation.kind != Annotation::Kind::Text) {
            return normalizeRect(annotation.x1, annotation.y1, annotation.x2,
                                 annotation.y2);
        }
        const float width = std::max(annotationTextWidth(annotation),
                                     annotation.fontSize * 0.6f);
        return D2D1::RectF(annotation.x1, annotation.y1, annotation.x1 + width,
                           annotation.y1 + annotation.fontSize * 1.35f);
    }

    int hitAnnotation(float x, float y)
    {
        for (int i = static_cast<int>(m_annotations.size()) - 1; i >= 0; --i) {
            const auto &annotation = m_annotations[static_cast<std::size_t>(i)];
            if (isLineLike(annotation.kind)) {
                if (pointSegmentDistance(x, y, annotation.x1, annotation.y1,
                                         annotation.x2, annotation.y2) <= 9.0f)
                {
                    return i;
                }
                continue;
            }
            const D2D1_RECT_F bounds = annotationBounds(annotation);
            const float margin =
                annotation.kind == Annotation::Kind::Text ? 4.0f : 7.0f;
            if (x >= bounds.left - margin && x <= bounds.right + margin &&
                y >= bounds.top - margin && y <= bounds.bottom + margin)
            {
                return i;
            }
        }
        return -1;
    }

    void pickPaletteColor(int index)
    {
        if (index < 0 || index >= static_cast<int>(m_palette.size())) {
            m_paletteOpen = false;
            return;
        }
        m_annotationColor = m_palette[static_cast<std::size_t>(index)].color;
        if (m_selectedAnnotation >= 0 &&
            m_selectedAnnotation < static_cast<int>(m_annotations.size()))
        {
            m_annotations[static_cast<std::size_t>(m_selectedAnnotation)]
                .color = m_annotationColor;
        }
        m_paletteOpen = false;
        if (m_hwnd) {
            InvalidateRect(m_hwnd, nullptr, FALSE);
        }
    }

    void deleteSelectedAnnotation()
    {
        if (m_selectedAnnotation < 0 ||
            m_selectedAnnotation >= static_cast<int>(m_annotations.size()))
        {
            m_selectedAnnotation = -1;
            return;
        }
        m_annotations.erase(m_annotations.begin() + m_selectedAnnotation);
        m_selectedAnnotation = -1;
        m_resizeAnnotationHandle = -1;
        clearOcrViewsOnly();
        if (m_hwnd) {
            InvalidateRect(m_hwnd, nullptr, FALSE);
        }
    }

    D2D1_POINT_2F annotationHandlePoint(const D2D1_RECT_F &bounds,
                                        int handle) const
    {
        switch (handle) {
        case 0:
            return D2D1::Point2F(bounds.left, bounds.top);
        case 1:
            return D2D1::Point2F((bounds.left + bounds.right) / 2.0f,
                                 bounds.top);
        case 2:
            return D2D1::Point2F(bounds.right, bounds.top);
        case 3:
            return D2D1::Point2F(bounds.right,
                                 (bounds.top + bounds.bottom) / 2.0f);
        case 4:
            return D2D1::Point2F(bounds.right, bounds.bottom);
        case 5:
            return D2D1::Point2F((bounds.left + bounds.right) / 2.0f,
                                 bounds.bottom);
        case 6:
            return D2D1::Point2F(bounds.left, bounds.bottom);
        case 7:
            return D2D1::Point2F(bounds.left,
                                 (bounds.top + bounds.bottom) / 2.0f);
        default:
            return D2D1::Point2F(-1000.0f, -1000.0f);
        }
    }

    int annotationHandleAt(const D2D1_RECT_F &bounds, float x, float y) const
    {
        for (int i = 0; i < 8; ++i) {
            const D2D1_POINT_2F point = annotationHandlePoint(bounds, i);
            if (std::abs(x - point.x) <= 7.0f && std::abs(y - point.y) <= 7.0f)
            {
                return i;
            }
        }
        return -1;
    }

    void setHandleCursor(int handle)
    {
        LPCWSTR cursor = reinterpret_cast<LPCWSTR>(IDC_SIZEALL);
        if (handle == 0 || handle == 4) {
            cursor = reinterpret_cast<LPCWSTR>(IDC_SIZENWSE);
        }
        else if (handle == 2 || handle == 6) {
            cursor = reinterpret_cast<LPCWSTR>(IDC_SIZENESW);
        }
        else if (handle == 1 || handle == 5) {
            cursor = reinterpret_cast<LPCWSTR>(IDC_SIZENS);
        }
        else if (handle == 3 || handle == 7) {
            cursor = reinterpret_cast<LPCWSTR>(IDC_SIZEWE);
        }
        SetCursor(LoadCursorW(nullptr, cursor));
    }

    void updateAnnotationResize(float x, float y)
    {
        if (m_selectedAnnotation < 0 ||
            m_selectedAnnotation >= static_cast<int>(m_annotations.size()))
        {
            return;
        }
        const D2D1_RECT_F original = m_dragAnnotationBounds;
        const float minSize =
            m_dragAnnotation.kind == Annotation::Kind::Text ? 8.0f : 1.0f;
        D2D1_RECT_F rect = original;
        const float cx = std::clamp(x, m_selection.left, m_selection.right);
        const float cy = std::clamp(y, m_selection.top, m_selection.bottom);
        const int handle = m_resizeAnnotationHandle;
        if (handle == 0 || handle == 6 || handle == 7) {
            rect.left = std::clamp(cx, m_selection.left, rect.right - minSize);
        }
        if (handle == 2 || handle == 3 || handle == 4) {
            rect.right = std::clamp(cx, rect.left + minSize, m_selection.right);
        }
        if (handle == 0 || handle == 1 || handle == 2) {
            rect.top = std::clamp(cy, m_selection.top, rect.bottom - minSize);
        }
        if (handle == 4 || handle == 5 || handle == 6) {
            rect.bottom =
                std::clamp(cy, rect.top + minSize, m_selection.bottom);
        }

        Annotation updated = m_dragAnnotation;
        if (!isLineLike(updated.kind) && updated.kind != Annotation::Kind::Text)
        {
            updated.x1 = rect.left;
            updated.y1 = rect.top;
            updated.x2 = rect.right;
            updated.y2 = rect.bottom;
        }
        else if (isLineLike(updated.kind)) {
            const float oldWidth = original.right - original.left;
            const float oldHeight = original.bottom - original.top;
            const float newWidth = rect.right - rect.left;
            const float newHeight = rect.bottom - rect.top;
            const auto mapX = [&](float value) {
                if (std::abs(oldWidth) < 0.001f) {
                    return rect.left + newWidth * 0.5f;
                }
                return rect.left +
                       (value - original.left) / oldWidth * newWidth;
            };
            const auto mapY = [&](float value) {
                if (std::abs(oldHeight) < 0.001f) {
                    return rect.top + newHeight * 0.5f;
                }
                return rect.top +
                       (value - original.top) / oldHeight * newHeight;
            };
            updated.x1 = mapX(updated.x1);
            updated.x2 = mapX(updated.x2);
            updated.y1 = mapY(updated.y1);
            updated.y2 = mapY(updated.y2);
        }
        else {
            const float oldWidth =
                std::max(original.right - original.left, 1.0f);
            const float oldHeight =
                std::max(original.bottom - original.top, 1.0f);
            const bool affectsLeft = handle == 0 || handle == 6 || handle == 7;
            const bool affectsRight = handle == 2 || handle == 3 || handle == 4;
            const bool affectsTop = handle == 0 || handle == 1 || handle == 2;
            const bool affectsBottom =
                handle == 4 || handle == 5 || handle == 6;
            const float scale = (affectsTop || affectsBottom)
                                    ? (rect.bottom - rect.top) / oldHeight
                                    : (rect.right - rect.left) / oldWidth;
            const float fontSize =
                std::clamp(updated.fontSize * scale, 8.0f, 200.0f);
            const float appliedScale = fontSize / updated.fontSize;
            updated.fontSize = fontSize;
            const float newWidth = oldWidth * appliedScale;
            const float newHeight = oldHeight * appliedScale;
            float newLeft = original.left;
            float newTop = original.top;
            if (affectsLeft) {
                newLeft = original.right - newWidth;
            }
            else if (!affectsRight) {
                newLeft = original.left + (oldWidth - newWidth) * 0.5f;
            }
            if (affectsTop) {
                newTop = original.bottom - newHeight;
            }
            else if (!affectsBottom) {
                newTop = original.top + (oldHeight - newHeight) * 0.5f;
            }
            newLeft = std::clamp(
                newLeft, m_selection.left,
                std::max(m_selection.left, m_selection.right - newWidth));
            newTop = std::clamp(
                newTop, m_selection.top,
                std::max(m_selection.top, m_selection.bottom - newHeight));
            updated.x1 = newLeft;
            updated.y1 = newTop;
        }
        m_annotations[static_cast<std::size_t>(m_selectedAnnotation)] =
            std::move(updated);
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
            std::wstring zh;
            std::wstring en;
        };

        const ShapeDef &shapeDef = shapeDefFor(m_shapeKind);
        const std::vector<ButtonDef> defs = {
            {ButtonId::Select, L"框选", L"Select"},
            {ButtonId::Shape,
             std::wstring(isChinese() ? shapeDef.zh : shapeDef.en) + L" ▾",
             std::wstring(isChinese() ? shapeDef.zh : shapeDef.en) + L" ▾"},
            {ButtonId::Text, L"文字", L"Text"},
            {ButtonId::Record, L"录制 ▾", L"Record ▾"},
            {ButtonId::Color, L"颜色", L"Color"},
            {ButtonId::Undo, L"撤销", L"Undo"},
            {ButtonId::Delete, L"删除", L"Delete"},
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
            float width = std::max(
                38.0f, std::ceil(measureText(m_uiFormat.Get(), label)) + 18.0f);
            if (def.id == ButtonId::Color) {
                width += 14.0f;
            }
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
                 (button.id == static_cast<int>(ButtonId::Select) ||
                  button.id == static_cast<int>(ButtonId::Shape) ||
                  button.id == static_cast<int>(ButtonId::Text))) ||
                (button.id == static_cast<int>(ButtonId::Record) &&
                 m_recordMenuOpen) ||
                (button.id == static_cast<int>(ButtonId::Color) &&
                 m_paletteOpen) ||
                (button.id == static_cast<int>(ButtonId::Ocr) && m_ocrActive);
            m_buttons.push_back(std::move(button));
            x += widths[i] + gap;
        }

        m_palette.clear();
        m_paletteRect = {};
        if (m_paletteOpen) {
            const auto &colors = paletteColors();
            constexpr float swatch = 24.0f;
            constexpr float swatchGap = 6.0f;
            constexpr float palettePadding = 8.0f;
            const float paletteWidth =
                static_cast<float>(colors.size()) * swatch +
                static_cast<float>(colors.size() - 1) * swatchGap +
                palettePadding * 2.0f;
            const float paletteHeight = swatch + palettePadding * 2.0f;
            float paletteX =
                std::clamp(m_toolbarRect.left, 4.0f,
                           std::max(4.0f, screenWidth - paletteWidth - 4.0f));
            float paletteY = barY - paletteHeight - 6.0f;
            if (paletteY < 4.0f) {
                paletteY = std::min(screenHeight - paletteHeight - 4.0f,
                                    barY + barHeight + 6.0f);
            }
            m_paletteRect =
                D2D1::RectF(paletteX, paletteY, paletteX + paletteWidth,
                            paletteY + paletteHeight);
            for (std::size_t i = 0; i < colors.size(); ++i) {
                const float sx = paletteX + palettePadding +
                                 static_cast<float>(i) * (swatch + swatchGap);
                const float sy = paletteY + palettePadding;
                m_palette.push_back(
                    {D2D1::RectF(sx, sy, sx + swatch, sy + swatch), colors[i]});
            }
        }

        m_shapeMenu.clear();
        m_shapeMenuRect = {};
        if (m_shapeMenuOpen) {
            const auto &shapeOptions = shapeDefs();
            constexpr int columns = 4;
            constexpr float itemWidth = 124.0f;
            constexpr float itemHeight = 32.0f;
            constexpr float itemGap = 6.0f;
            constexpr float menuPadding = 8.0f;
            const int rows =
                (static_cast<int>(shapeOptions.size()) + columns - 1) / columns;
            const float menuWidth = static_cast<float>(columns) * itemWidth +
                                    static_cast<float>(columns - 1) * itemGap +
                                    menuPadding * 2.0f;
            const float menuHeight = static_cast<float>(rows) * itemHeight +
                                     static_cast<float>(rows - 1) * itemGap +
                                     menuPadding * 2.0f;
            const float menuX =
                std::clamp(m_toolbarRect.left, 4.0f,
                           std::max(4.0f, screenWidth - menuWidth - 4.0f));
            float menuY = barY - menuHeight - 6.0f;
            if (menuY < 4.0f) {
                menuY = std::min(screenHeight - menuHeight - 4.0f,
                                 barY + barHeight + 6.0f);
            }
            m_shapeMenuRect = D2D1::RectF(menuX, menuY, menuX + menuWidth,
                                          menuY + menuHeight);
            for (std::size_t i = 0; i < shapeOptions.size(); ++i) {
                const int column = static_cast<int>(i) % columns;
                const int row = static_cast<int>(i) / columns;
                ShapeMenuItem item;
                item.kind = shapeOptions[i].kind;
                item.label =
                    isChinese() ? shapeOptions[i].zh : shapeOptions[i].en;
                const float itemX =
                    menuX + menuPadding +
                    static_cast<float>(column) * (itemWidth + itemGap);
                const float itemY =
                    menuY + menuPadding +
                    static_cast<float>(row) * (itemHeight + itemGap);
                item.rect = D2D1::RectF(itemX, itemY, itemX + itemWidth,
                                        itemY + itemHeight);
                item.active = item.kind == m_shapeKind;
                m_shapeMenu.push_back(std::move(item));
            }
        }

        m_recordMenu.clear();
        m_recordMenuRect = {};
        if (m_recordMenuOpen) {
            struct RecordDef
            {
                RecordingFormat format;
                const wchar_t *zh;
                const wchar_t *en;
            };

            constexpr std::array<RecordDef, 2> recordDefs{{
                {RecordingFormat::Gif, L"录制 GIF", L"Record GIF"},
                {RecordingFormat::Mp4, L"录制 MP4", L"Record MP4"},
            }};
            constexpr float recordWidth = 156.0f;
            constexpr float recordItemHeight = 32.0f;
            constexpr float recordGap = 4.0f;
            constexpr float recordPadding = 8.0f;
            const float menuHeight =
                static_cast<float>(recordDefs.size()) * recordItemHeight +
                static_cast<float>(recordDefs.size() - 1) * recordGap +
                recordPadding * 2.0f;
            const float menuX =
                std::clamp(m_toolbarRect.left, 4.0f,
                           std::max(4.0f, screenWidth - recordWidth - 4.0f));
            float menuY = barY - menuHeight - 6.0f;
            if (menuY < 4.0f) {
                menuY = std::min(screenHeight - menuHeight - 4.0f,
                                 barY + barHeight + 6.0f);
            }
            m_recordMenuRect = D2D1::RectF(menuX, menuY, menuX + recordWidth,
                                           menuY + menuHeight);
            for (std::size_t i = 0; i < recordDefs.size(); ++i) {
                RecordMenuItem item;
                item.format = recordDefs[i].format;
                item.label = isChinese() ? recordDefs[i].zh : recordDefs[i].en;
                const float itemY =
                    menuY + recordPadding +
                    static_cast<float>(i) * (recordItemHeight + recordGap);
                item.rect = D2D1::RectF(menuX + recordPadding, itemY,
                                        menuX + recordWidth - recordPadding,
                                        itemY + recordItemHeight);
                m_recordMenu.push_back(std::move(item));
            }
        }
    }

    int hitRecordMenu(float x, float y) const
    {
        for (std::size_t i = 0; i < m_recordMenu.size(); ++i) {
            const auto &rect = m_recordMenu[i].rect;
            if (x >= rect.left && x <= rect.right && y >= rect.top &&
                y <= rect.bottom)
            {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    bool pointInRecordMenu(float x, float y) const
    {
        return m_recordMenuOpen && x >= m_recordMenuRect.left &&
               x <= m_recordMenuRect.right && y >= m_recordMenuRect.top &&
               y <= m_recordMenuRect.bottom;
    }

    void startRecordingFormat(RecordingFormat format)
    {
        m_recordMenuOpen = false;
        if (!m_hasSelection || !m_request.startRecording) {
            if (m_hwnd) {
                InvalidateRect(m_hwnd, nullptr, FALSE);
            }
            return;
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
        int width = right - left;
        int height = bottom - top;
        if (width < 2 || height < 2) {
            return;
        }
        // H.264 requires even dimensions; GIF also works with the same crop.
        width &= ~1;
        height &= ~1;
        const int absoluteX = m_request.desktop.originX + left;
        const int absoluteY = m_request.desktop.originY + top;
        auto callback = m_request.startRecording;
        hideOverlay();
        callback(absoluteX, absoluteY, width, height, format);
    }

    int hitShapeMenu(float x, float y) const
    {
        for (std::size_t i = 0; i < m_shapeMenu.size(); ++i) {
            const auto &rect = m_shapeMenu[i].rect;
            if (x >= rect.left && x <= rect.right && y >= rect.top &&
                y <= rect.bottom)
            {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    bool pointInShapeMenu(float x, float y) const
    {
        return m_shapeMenuOpen && x >= m_shapeMenuRect.left &&
               x <= m_shapeMenuRect.right && y >= m_shapeMenuRect.top &&
               y <= m_shapeMenuRect.bottom;
    }

    void selectShapeKind(Annotation::Kind kind)
    {
        m_shapeKind = kind;
        m_tool = ButtonId::Shape;
        m_shapeMenuOpen = false;
        m_hoveredShapeItem = -1;
        m_paletteOpen = false;
        clearOcrViewsOnly();
        if (m_hwnd) {
            InvalidateRect(m_hwnd, nullptr, FALSE);
        }
    }

    int hitPalette(float x, float y) const
    {
        for (std::size_t i = 0; i < m_palette.size(); ++i) {
            const auto &rect = m_palette[i].rect;
            if (x >= rect.left && x <= rect.right && y >= rect.top &&
                y <= rect.bottom)
            {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    bool pointInPalette(float x, float y) const
    {
        return m_paletteOpen && x >= m_paletteRect.left &&
               x <= m_paletteRect.right && y >= m_paletteRect.top &&
               y <= m_paletteRect.bottom;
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
        // A layered popup EDIT owns the keyboard/IME input while staying
        // invisible; the overlay paints the editable text and its border.
        POINT screenPoint{left, top};
        ClientToScreen(m_hwnd, &screenPoint);
        m_editHwnd = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT, L"EDIT", L"",
            WS_POPUP | WS_VISIBLE | ES_AUTOHSCROLL, screenPoint.x,
            screenPoint.y, width, height, m_hwnd, nullptr,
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
        SetLayeredWindowAttributes(m_editHwnd, 0, 0, LWA_ALPHA);
        m_editPreviousProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
            m_editHwnd, GWLP_WNDPROC,
            reinterpret_cast<LONG_PTR>(&Win32ScreenshotOverlay::editProc)));
        m_editRect = D2D1::RectF(
            static_cast<float>(left), static_cast<float>(top),
            static_cast<float>(left + width), static_cast<float>(top + height));
        m_editColor = m_annotationColor;
        m_editCaretVisible = true;
        m_selectedAnnotation = -1;
        SetTimer(m_hwnd, kTimerCaret, 500, nullptr);
        SetFocus(m_editHwnd);
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }

    std::wstring currentEditText() const
    {
        if (!m_editHwnd) {
            return {};
        }
        const int length = GetWindowTextLengthW(m_editHwnd);
        if (length <= 0) {
            return {};
        }
        std::wstring text(static_cast<std::size_t>(length), L'\0');
        GetWindowTextW(m_editHwnd, text.data(), length + 1);
        return text;
    }

    std::wstring currentEditComposition() const
    {
        if (!m_editHwnd) {
            return {};
        }
        HIMC context = ImmGetContext(m_editHwnd);
        if (!context) {
            return {};
        }
        std::wstring result;
        const LONG bytes =
            ImmGetCompositionStringW(context, GCS_COMPSTR, nullptr, 0);
        if (bytes > 0) {
            result.resize(static_cast<std::size_t>(bytes / sizeof(wchar_t)));
            ImmGetCompositionStringW(context, GCS_COMPSTR, result.data(),
                                     static_cast<DWORD>(bytes));
        }
        ImmReleaseContext(m_editHwnd, context);
        return result;
    }

    void commitTextEdit()
    {
        if (!m_editHwnd) {
            return;
        }
        const std::wstring raw = currentEditText();
        const float x = m_editX;
        const float y = m_editY;
        const D2D1_COLOR_F color = m_editColor;
        destroyTextEdit(false);
        const auto first = raw.find_first_not_of(L" \t\r\n");
        if (first != std::wstring::npos) {
            const auto last = raw.find_last_not_of(L" \t\r\n");
            Annotation annotation;
            annotation.kind = Annotation::Kind::Text;
            annotation.x1 = x;
            annotation.y1 = y;
            annotation.text = wideToUtf8(raw.substr(first, last - first + 1));
            annotation.fontSize = 20.0f;
            annotation.color = color;
            m_annotations.push_back(std::move(annotation));
            m_selectedAnnotation = static_cast<int>(m_annotations.size()) - 1;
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
        if (m_hwnd) {
            KillTimer(m_hwnd, kTimerCaret);
        }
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
        m_editRect = {};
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
            const float boxWidth =
                std::max(view.box.right - view.box.left, 1.0f);
            const float boxHeight =
                std::max(view.box.bottom - view.box.top, 1.0f);
            view.text = utf8ToWide(region.text);
            const float fontSize =
                std::clamp(region.height * 0.72f, 11.0f, 48.0f);
            auto format = createFormat(fontSize);
            if (format) {
                m_dwrite->CreateTextLayout(
                    view.text.c_str(), static_cast<UINT32>(view.text.size()),
                    format.Get(), 4096.0f, 60.0f, &view.layout);
            }
            if (!view.layout) {
                continue;
            }
            view.layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            view.layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
            float layoutWidth = 0.0f;
            float layoutHeight = 0.0f;
            if (!measureLayoutBounds(view.layout.Get(),
                                     static_cast<UINT32>(view.text.size()),
                                     layoutWidth, layoutHeight))
            {
                continue;
            }
            view.layoutWidth = std::max(layoutWidth, 1.0f);
            view.layoutHeight = std::max(layoutHeight, 1.0f);
            view.scaleX = boxWidth / view.layoutWidth;
            view.scaleY = boxHeight / view.layoutHeight;
            m_ocrViews.push_back(std::move(view));
        }
        m_ocrActive = true;
        m_tool = ButtonId::Select;
        clearOcrSelection();
        clearStatus();
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }

    bool mapOcrPointToPosition(const OcrRegionView &view, float x, float y,
                               UINT32 &position) const
    {
        if (!view.layout) {
            return false;
        }
        const float localX =
            std::clamp((x - view.box.left) / std::max(view.scaleX, 0.0001f),
                       0.0f, view.layoutWidth);
        const float localY =
            std::clamp((y - view.box.top) / std::max(view.scaleY, 0.0001f),
                       0.0f, view.layoutHeight);
        BOOL trailing = FALSE;
        BOOL inside = FALSE;
        DWRITE_HIT_TEST_METRICS metrics{};
        if (FAILED(view.layout->HitTestPoint(localX, localY, &trailing, &inside,
                                             &metrics)))
        {
            return false;
        }
        const UINT32 mapped =
            metrics.textPosition + (trailing ? metrics.length : 0);
        position =
            std::min<UINT32>(mapped, static_cast<UINT32>(view.text.size()));
        return true;
    }

    int ocrRegionAt(float x, float y) const
    {
        for (std::size_t i = 0; i < m_ocrViews.size(); ++i) {
            const auto &box = m_ocrViews[i].box;
            if (x >= box.left - 2.0f && x <= box.right + 2.0f &&
                y >= box.top - 2.0f && y <= box.bottom + 2.0f)
            {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    struct OcrHit
    {
        int region = -1;
        UINT32 position = 0;
    };

    OcrHit nearestOcrPoint(float x, float y) const
    {
        if (m_ocrViews.empty()) {
            return {};
        }
        int best = -1;
        float bestDistance = std::numeric_limits<float>::max();
        for (std::size_t i = 0; i < m_ocrViews.size(); ++i) {
            const auto &box = m_ocrViews[i].box;
            const float dx = x < box.left    ? box.left - x
                             : x > box.right ? x - box.right
                                             : 0.0f;
            const float dy = y < box.top      ? box.top - y
                             : y > box.bottom ? y - box.bottom
                                              : 0.0f;
            const float distance = dx * dx + dy * dy * 4.0f;
            if (distance < bestDistance) {
                bestDistance = distance;
                best = static_cast<int>(i);
            }
        }
        if (best < 0) {
            return {};
        }
        OcrHit hit;
        hit.region = best;
        mapOcrPointToPosition(m_ocrViews[static_cast<std::size_t>(best)], x, y,
                              hit.position);
        return hit;
    }

    bool ocrSelectionRangeFor(int region, UINT32 &start, UINT32 &length) const
    {
        if (!hasOcrSelection() || region < 0 ||
            region >= static_cast<int>(m_ocrViews.size()))
        {
            return false;
        }
        int startRegion = m_ocrAnchorRegion;
        int endRegion = m_ocrFocusRegion;
        UINT32 startPos = m_ocrAnchorPos;
        UINT32 endPos = m_ocrFocusPos;
        if (endRegion < startRegion ||
            (endRegion == startRegion && endPos < startPos))
        {
            std::swap(startRegion, endRegion);
            std::swap(startPos, endPos);
        }
        if (region < startRegion || region > endRegion) {
            return false;
        }
        const auto &view = m_ocrViews[static_cast<std::size_t>(region)];
        const UINT32 textLength = static_cast<UINT32>(view.text.size());
        if (startRegion == endRegion) {
            start = std::min(startPos, textLength);
            const UINT32 end = std::min(endPos, textLength);
            if (end <= start) {
                return false;
            }
            length = end - start;
            return true;
        }
        if (region == startRegion) {
            start = std::min(startPos, textLength);
            if (textLength <= start) {
                return false;
            }
            length = textLength - start;
            return true;
        }
        if (region == endRegion) {
            start = 0;
            length = std::min(endPos, textLength);
            return length > 0;
        }
        start = 0;
        length = textLength;
        return length > 0;
    }

    void selectOcrLine(int region)
    {
        if (region < 0 || region >= static_cast<int>(m_ocrViews.size())) {
            return;
        }
        const auto &view = m_ocrViews[static_cast<std::size_t>(region)];
        m_ocrAnchorRegion = region;
        m_ocrAnchorPos = 0;
        m_ocrFocusRegion = region;
        m_ocrFocusPos = static_cast<UINT32>(view.text.size());
        clearStatus();
        if (m_hwnd) {
            InvalidateRect(m_hwnd, nullptr, FALSE);
        }
    }

    void selectAllOcr()
    {
        if (!m_ocrActive || m_ocrViews.empty()) {
            return;
        }
        m_ocrAnchorRegion = 0;
        m_ocrAnchorPos = 0;
        m_ocrFocusRegion = static_cast<int>(m_ocrViews.size()) - 1;
        m_ocrFocusPos = static_cast<UINT32>(m_ocrViews.back().text.size());
        clearStatus();
        if (m_hwnd) {
            InvalidateRect(m_hwnd, nullptr, FALSE);
        }
    }

    std::string selectedOcrText() const
    {
        if (!hasOcrSelection()) {
            return {};
        }
        int startRegion = m_ocrAnchorRegion;
        int endRegion = m_ocrFocusRegion;
        UINT32 startPos = m_ocrAnchorPos;
        UINT32 endPos = m_ocrFocusPos;
        if (endRegion < startRegion ||
            (endRegion == startRegion && endPos < startPos))
        {
            std::swap(startRegion, endRegion);
            std::swap(startPos, endPos);
        }
        std::string result;
        for (int region = startRegion;
             region <= endRegion &&
             region < static_cast<int>(m_ocrViews.size());
             ++region)
        {
            const auto &view = m_ocrViews[static_cast<std::size_t>(region)];
            const UINT32 textLength = static_cast<UINT32>(view.text.size());
            UINT32 start = region == startRegion ? startPos : 0;
            UINT32 end = region == endRegion ? endPos : textLength;
            start = std::min(start, textLength);
            end = std::min(end, textLength);
            if (end <= start) {
                continue;
            }
            if (!result.empty()) {
                result.push_back('\n');
            }
            result += wideToUtf8(view.text.substr(start, end - start));
        }
        return result;
    }

    void copyOcrText(bool closeAfter)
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
        if (closeAfter) {
            if (m_request.notify) {
                m_request.notify(isChinese() ? "OCR 文字已复制到剪贴板"
                                             : "OCR text copied to clipboard",
                                 false);
            }
            hideOverlay();
            return;
        }
        setStatus(tr(L"已复制选中文字", L"Selected text copied"), false);
        InvalidateRect(m_hwnd, nullptr, FALSE);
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
            m_paletteOpen = false;
            m_shapeMenuOpen = false;
            m_recordMenuOpen = false;
            if (m_ocrActive) {
                clearOcrViewsOnly();
            }
            break;
        case ButtonId::Shape:
            m_tool = ButtonId::Shape;
            m_paletteOpen = false;
            m_recordMenuOpen = false;
            m_shapeMenuOpen = !m_shapeMenuOpen;
            m_hoveredShapeItem = -1;
            clearOcrViewsOnly();
            break;
        case ButtonId::Text:
            m_tool = ButtonId::Text;
            m_paletteOpen = false;
            m_shapeMenuOpen = false;
            m_recordMenuOpen = false;
            clearOcrViewsOnly();
            break;
        case ButtonId::Record:
            m_paletteOpen = false;
            m_shapeMenuOpen = false;
            m_recordMenuOpen = !m_recordMenuOpen;
            m_hoveredRecordItem = -1;
            clearOcrViewsOnly();
            break;
        case ButtonId::Color:
            m_shapeMenuOpen = false;
            m_recordMenuOpen = false;
            m_paletteOpen = !m_paletteOpen;
            break;
        case ButtonId::Undo:
            if (!m_annotations.empty()) {
                m_annotations.pop_back();
                if (m_selectedAnnotation >=
                    static_cast<int>(m_annotations.size()))
                {
                    m_selectedAnnotation =
                        static_cast<int>(m_annotations.size()) - 1;
                }
            }
            clearOcrViewsOnly();
            break;
        case ButtonId::Delete:
            deleteSelectedAnnotation();
            break;
        case ButtonId::Ocr:
            if (m_ocrActive) {
                copyOcrText(true);
                return;
            }
            if (m_ocrBusy) {
                return;
            }
            m_shapeMenuOpen = false;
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
            if (button.id == static_cast<int>(ButtonId::Color)) {
                const D2D1_POINT_2F center = D2D1::Point2F(
                    button.rect.left + 13.0f,
                    (button.rect.top + button.rect.bottom) / 2.0f);
                m_brush->SetColor(m_annotationColor);
                m_renderTarget->FillEllipse(D2D1::Ellipse(center, 6.0f, 6.0f),
                                            m_brush.Get());
                m_brush->SetColor(D2D1::ColorF(1, 1, 1, 0.85f));
                m_renderTarget->DrawEllipse(D2D1::Ellipse(center, 6.0f, 6.0f),
                                            m_brush.Get(), 1.0f);
                D2D1_RECT_F labelRect = button.rect;
                labelRect.left += 12.0f;
                drawTextLine(m_uiFormat.Get(), button.label, labelRect,
                             D2D1::ColorF(1, 1, 1, 1),
                             DWRITE_TEXT_ALIGNMENT_CENTER);
            }
            else {
                drawTextLine(m_uiFormat.Get(), button.label, button.rect,
                             D2D1::ColorF(1, 1, 1, 1),
                             DWRITE_TEXT_ALIGNMENT_CENTER);
            }
        }
        if (m_paletteOpen && !m_palette.empty()) {
            fillRoundedRect(m_paletteRect, 8.0f,
                            D2D1::ColorF(0.11f, 0.11f, 0.13f, 0.96f));
            for (const auto &swatch : m_palette) {
                m_brush->SetColor(swatch.color);
                m_renderTarget->FillRoundedRectangle(
                    D2D1::RoundedRect(swatch.rect, 4.0f, 4.0f), m_brush.Get());
                const bool selected =
                    std::abs(swatch.color.r - m_annotationColor.r) < 0.01f &&
                    std::abs(swatch.color.g - m_annotationColor.g) < 0.01f &&
                    std::abs(swatch.color.b - m_annotationColor.b) < 0.01f;
                m_brush->SetColor(selected ? D2D1::ColorF(1, 1, 1, 1)
                                           : D2D1::ColorF(1, 1, 1, 0.35f));
                m_renderTarget->DrawRoundedRectangle(
                    D2D1::RoundedRect(swatch.rect, 4.0f, 4.0f), m_brush.Get(),
                    selected ? 2.0f : 1.0f);
            }
        }
        if (m_shapeMenuOpen && !m_shapeMenu.empty()) {
            fillRoundedRect(m_shapeMenuRect, 8.0f,
                            D2D1::ColorF(0.11f, 0.11f, 0.13f, 0.96f));
            for (std::size_t i = 0; i < m_shapeMenu.size(); ++i) {
                const auto &item = m_shapeMenu[i];
                if (item.active) {
                    fillRoundedRect(item.rect, 5.0f,
                                    D2D1::ColorF(0.15f, 0.42f, 0.9f, 0.95f));
                }
                else if (static_cast<int>(i) == m_hoveredShapeItem) {
                    fillRoundedRect(item.rect, 5.0f,
                                    D2D1::ColorF(0.3f, 0.3f, 0.33f, 0.95f));
                }
                drawTextLine(m_uiFormat.Get(), item.label, item.rect,
                             D2D1::ColorF(1, 1, 1, 1),
                             DWRITE_TEXT_ALIGNMENT_CENTER);
            }
        }
        if (m_recordMenuOpen && !m_recordMenu.empty()) {
            fillRoundedRect(m_recordMenuRect, 8.0f,
                            D2D1::ColorF(0.11f, 0.11f, 0.13f, 0.96f));
            for (std::size_t i = 0; i < m_recordMenu.size(); ++i) {
                const auto &item = m_recordMenu[i];
                if (static_cast<int>(i) == m_hoveredRecordItem) {
                    fillRoundedRect(item.rect, 5.0f,
                                    D2D1::ColorF(0.3f, 0.3f, 0.33f, 0.95f));
                }
                drawTextLine(m_uiFormat.Get(), item.label, item.rect,
                             D2D1::ColorF(1, 1, 1, 1),
                             DWRITE_TEXT_ALIGNMENT_CENTER);
            }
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
        if (!m_ocrActive || m_ocrViews.empty() || !hasOcrSelection()) {
            return;
        }
        const D2D1_COLOR_F highlight = D2D1::ColorF(0x0078D7, 0.32f);
        for (std::size_t i = 0; i < m_ocrViews.size(); ++i) {
            UINT32 start = 0;
            UINT32 length = 0;
            if (!ocrSelectionRangeFor(static_cast<int>(i), start, length)) {
                continue;
            }
            const auto &view = m_ocrViews[i];
            if (!view.layout) {
                continue;
            }
            UINT32 count = 0;
            view.layout->HitTestTextRange(start, length, 0.0f, 0.0f, nullptr, 0,
                                          &count);
            if (count == 0) {
                continue;
            }
            std::vector<DWRITE_HIT_TEST_METRICS> metrics(count);
            UINT32 actual = 0;
            if (FAILED(view.layout->HitTestTextRange(
                    start, length, 0.0f, 0.0f, metrics.data(), count, &actual)))
            {
                continue;
            }
            for (UINT32 index = 0; index < actual; ++index) {
                const auto &m = metrics[index];
                const D2D1_RECT_F rect = D2D1::RectF(
                    view.box.left + m.left * view.scaleX,
                    view.box.top + m.top * view.scaleY,
                    view.box.left + (m.left + m.width) * view.scaleX,
                    view.box.top + (m.top + m.height) * view.scaleY);
                fillRect(rect, highlight);
            }
        }
    }

    void paintTextEdit()
    {
        if (!m_editHwnd || !m_dwrite || !m_brush || !m_renderTarget) {
            return;
        }
        const D2D1_RECT_F box = m_editRect;
        if (box.right <= box.left || box.bottom <= box.top) {
            return;
        }
        m_brush->SetColor(
            D2D1::ColorF(m_editColor.r, m_editColor.g, m_editColor.b, 0.95f));
        m_renderTarget->DrawRectangle(box, m_brush.Get(), 1.0f);

        const std::wstring text = currentEditText();
        const std::wstring composition = currentEditComposition();
        const std::wstring display = text + composition;
        auto format = createFormat(20.0f);
        if (!format) {
            return;
        }
        ComPtr<IDWriteTextLayout> layout;
        m_dwrite->CreateTextLayout(display.c_str(),
                                   static_cast<UINT32>(display.size()),
                                   format.Get(), 4096.0f, 60.0f, &layout);
        if (!layout) {
            return;
        }
        layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);

        const DWORD selection =
            static_cast<DWORD>(SendMessageW(m_editHwnd, EM_GETSEL, 0, 0));
        const UINT32 selStart =
            std::min<UINT32>(LOWORD(selection), text.size());
        const UINT32 selEnd = std::min<UINT32>(HIWORD(selection), text.size());
        if (selEnd > selStart) {
            UINT32 count = 0;
            layout->HitTestTextRange(selStart, selEnd - selStart, 0.0f, 0.0f,
                                     nullptr, 0, &count);
            if (count > 0) {
                std::vector<DWRITE_HIT_TEST_METRICS> metrics(count);
                UINT32 actual = 0;
                layout->HitTestTextRange(selStart, selEnd - selStart, 0.0f,
                                         0.0f, metrics.data(), count, &actual);
                for (UINT32 i = 0; i < actual; ++i) {
                    fillRect(D2D1::RectF(
                                 m_editX + metrics[i].left,
                                 m_editY + metrics[i].top,
                                 m_editX + metrics[i].left + metrics[i].width,
                                 m_editY + metrics[i].top + metrics[i].height),
                             D2D1::ColorF(m_editColor.r, m_editColor.g,
                                          m_editColor.b, 0.35f));
                }
            }
        }

        if (!display.empty()) {
            m_brush->SetColor(m_editColor);
            m_renderTarget->DrawTextLayout(D2D1::Point2F(m_editX, m_editY),
                                           layout.Get(), m_brush.Get(),
                                           D2D1_DRAW_TEXT_OPTIONS_CLIP);
            if (!composition.empty()) {
                const float textWidth = measureText(format.Get(), text);
                const float displayWidth = measureText(format.Get(), display);
                m_brush->SetColor(m_editColor);
                m_renderTarget->DrawLine(
                    D2D1::Point2F(m_editX + textWidth, m_editY + 23.0f),
                    D2D1::Point2F(m_editX + displayWidth, m_editY + 23.0f),
                    m_brush.Get(), 1.0f);
            }
        }
        if (selStart == selEnd && m_editCaretVisible) {
            FLOAT caretX = 0.0f;
            FLOAT caretY = 0.0f;
            DWRITE_HIT_TEST_METRICS metrics{};
            if (SUCCEEDED(layout->HitTestTextPosition(selStart, FALSE, &caretX,
                                                      &caretY, &metrics)))
            {
                m_brush->SetColor(m_editColor);
                m_renderTarget->DrawLine(
                    D2D1::Point2F(m_editX + caretX, m_editY + 2.0f),
                    D2D1::Point2F(m_editX + caretX, m_editY + 22.0f),
                    m_brush.Get(), 1.5f);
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
            if (m_selectedAnnotation >= 0 &&
                m_selectedAnnotation < static_cast<int>(m_annotations.size()))
            {
                const D2D1_RECT_F bounds =
                    annotationBounds(m_annotations[static_cast<std::size_t>(
                        m_selectedAnnotation)]);
                m_brush->SetColor(D2D1::ColorF(0.35f, 0.75f, 1.0f, 0.95f));
                m_renderTarget->DrawRectangle(bounds, m_brush.Get(), 1.5f);
                for (int i = 0; i < 8; ++i) {
                    const D2D1_POINT_2F point =
                        annotationHandlePoint(bounds, i);
                    const D2D1_RECT_F handle =
                        D2D1::RectF(point.x - 4.0f, point.y - 4.0f,
                                    point.x + 4.0f, point.y + 4.0f);
                    fillRect(handle, D2D1::ColorF(1, 1, 1, 1));
                    m_brush->SetColor(D2D1::ColorF(0.35f, 0.75f, 1.0f, 0.95f));
                    m_renderTarget->DrawRectangle(handle, m_brush.Get(), 1.0f);
                }
            }
            if (m_dragMode == DragMode::Annotate) {
                Annotation preview;
                preview.kind = m_shapeKind;
                preview.x1 = m_dragStart.x;
                preview.y1 = m_dragStart.y;
                preview.x2 = m_dragCurrent.x;
                preview.y2 = m_dragCurrent.y;
                preview.color = m_annotationColor;
                drawAnnotation(m_renderTarget.Get(), m_brush.Get(),
                               m_dwrite.Get(), preview, D2D1::Point2F(0, 0));
            }
            paintOcrViews();
            paintTextEdit();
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
        if (m_buttons.empty() || (m_shapeMenuOpen && m_shapeMenu.empty()) ||
            (m_paletteOpen && m_palette.empty()) ||
            (m_recordMenuOpen && m_recordMenu.empty()))
        {
            ensureGraphics();
            layoutToolbar();
        }
        if (m_recordMenuOpen) {
            const int item = hitRecordMenu(x, y);
            if (item >= 0) {
                startRecordingFormat(
                    m_recordMenu[static_cast<std::size_t>(item)].format);
                return;
            }
            if (pointInRecordMenu(x, y)) {
                return;
            }
            if (hitButton(x, y) != static_cast<int>(ButtonId::Record)) {
                m_recordMenuOpen = false;
            }
        }
        if (m_shapeMenuOpen) {
            const int item = hitShapeMenu(x, y);
            if (item >= 0) {
                selectShapeKind(
                    m_shapeMenu[static_cast<std::size_t>(item)].kind);
                return;
            }
            if (pointInShapeMenu(x, y)) {
                return;
            }
            if (hitButton(x, y) != static_cast<int>(ButtonId::Shape)) {
                m_shapeMenuOpen = false;
            }
        }
        if (m_paletteOpen) {
            const int swatch = hitPalette(x, y);
            if (swatch >= 0) {
                pickPaletteColor(swatch);
                return;
            }
            if (pointInPalette(x, y)) {
                return;
            }
            if (hitButton(x, y) != static_cast<int>(ButtonId::Color)) {
                m_paletteOpen = false;
            }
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

        if (m_ocrActive) {
            const int region = ocrRegionAt(x, y);
            if (region >= 0) {
                UINT32 position = 0;
                mapOcrPointToPosition(
                    m_ocrViews[static_cast<std::size_t>(region)], x, y,
                    position);
                m_ocrAnchorRegion = region;
                m_ocrAnchorPos = position;
                m_ocrFocusRegion = region;
                m_ocrFocusPos = position;
                m_dragMode = DragMode::OcrSelect;
                SetCapture(m_hwnd);
                clearStatus();
            }
            else {
                clearOcrSelection();
                clearStatus();
                m_dragMode = DragMode::None;
            }
            InvalidateRect(m_hwnd, nullptr, FALSE);
            return;
        }
        if (!m_hasSelection) {
            clearSelectionContent();
            m_tool = ButtonId::Select;
            m_dragMode = DragMode::NewSelection;
            SetCapture(m_hwnd);
            InvalidateRect(m_hwnd, nullptr, FALSE);
            return;
        }
        if (m_tool == ButtonId::Select && !pointInSelection(x, y)) {
            m_hasSelection = false;
            m_selection = {};
            clearSelectionContent();
            m_dragMode = DragMode::NewSelection;
            SetCapture(m_hwnd);
            InvalidateRect(m_hwnd, nullptr, FALSE);
            return;
        }
        if (m_tool != ButtonId::Select && m_selectedAnnotation >= 0 &&
            m_selectedAnnotation < static_cast<int>(m_annotations.size()))
        {
            const int annotationHandle = annotationHandleAt(
                annotationBounds(m_annotations[static_cast<std::size_t>(
                    m_selectedAnnotation)]),
                x, y);
            if (annotationHandle >= 0) {
                clearOcrViewsOnly();
                m_resizeAnnotationHandle = annotationHandle;
                m_dragAnnotation = m_annotations[static_cast<std::size_t>(
                    m_selectedAnnotation)];
                m_dragAnnotationBounds = annotationBounds(m_dragAnnotation);
                m_dragStart = D2D1::Point2F(x, y);
                m_dragMode = DragMode::ResizeAnnotation;
                SetCapture(m_hwnd);
                InvalidateRect(m_hwnd, nullptr, FALSE);
                return;
            }
        }
        switch (m_tool) {
        case ButtonId::Select: {
            const int handle = hitHandle(x, y);
            int annotationHandle = -1;
            if (handle < 0 && m_selectedAnnotation >= 0 &&
                m_selectedAnnotation < static_cast<int>(m_annotations.size()))
            {
                annotationHandle = annotationHandleAt(
                    annotationBounds(m_annotations[static_cast<std::size_t>(
                        m_selectedAnnotation)]),
                    x, y);
            }
            const int annotation =
                handle < 0 && annotationHandle < 0 ? hitAnnotation(x, y) : -1;
            if (handle >= 0) {
                clearOcrViewsOnly();
                m_resizeHandle = handle;
                m_dragStartSelection = m_selection;
                m_dragMode = DragMode::ResizeSelection;
                SetCapture(m_hwnd);
            }
            else if (annotationHandle >= 0) {
                clearOcrViewsOnly();
                m_resizeAnnotationHandle = annotationHandle;
                m_dragAnnotation = m_annotations[static_cast<std::size_t>(
                    m_selectedAnnotation)];
                m_dragAnnotationBounds = annotationBounds(m_dragAnnotation);
                m_dragStart = D2D1::Point2F(x, y);
                m_dragMode = DragMode::ResizeAnnotation;
                SetCapture(m_hwnd);
            }
            else if (annotation >= 0) {
                clearOcrViewsOnly();
                m_selectedAnnotation = annotation;
                m_movingAnnotation = annotation;
                m_dragAnnotation =
                    m_annotations[static_cast<std::size_t>(annotation)];
                m_dragStart = D2D1::Point2F(x, y);
                m_dragMode = DragMode::MoveAnnotation;
                SetCapture(m_hwnd);
            }
            else if (pointInSelection(x, y)) {
                clearOcrViewsOnly();
                m_selectedAnnotation = -1;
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
        case ButtonId::Shape:
            if (pointInSelection(x, y)) {
                m_selectedAnnotation = -1;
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
        if (m_shapeMenuOpen) {
            const int hoveredItem = hitShapeMenu(x, y);
            if (hoveredItem != m_hoveredShapeItem) {
                m_hoveredShapeItem = hoveredItem;
                InvalidateRect(m_hwnd, nullptr, FALSE);
            }
        }
        if (m_recordMenuOpen) {
            const int hoveredItem = hitRecordMenu(x, y);
            if (hoveredItem != m_hoveredRecordItem) {
                m_hoveredRecordItem = hoveredItem;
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
        case DragMode::MoveAnnotation: {
            if (m_movingAnnotation >= 0 &&
                m_movingAnnotation < static_cast<int>(m_annotations.size()))
            {
                const float dx = x - m_dragStart.x;
                const float dy = y - m_dragStart.y;
                const D2D1_RECT_F bounds = annotationBounds(m_dragAnnotation);
                float finalDx = dx;
                float finalDy = dy;
                const float minDx = m_selection.left - bounds.left;
                const float maxDx = m_selection.right - bounds.right;
                if (minDx <= maxDx) {
                    finalDx = std::clamp(dx, minDx, maxDx);
                }
                const float minDy = m_selection.top - bounds.top;
                const float maxDy = m_selection.bottom - bounds.bottom;
                if (minDy <= maxDy) {
                    finalDy = std::clamp(dy, minDy, maxDy);
                }
                Annotation moved = m_dragAnnotation;
                moved.x1 += finalDx;
                moved.y1 += finalDy;
                moved.x2 += finalDx;
                moved.y2 += finalDy;
                m_annotations[static_cast<std::size_t>(m_movingAnnotation)] =
                    std::move(moved);
            }
            break;
        }
        case DragMode::ResizeAnnotation:
            updateAnnotationResize(x, y);
            break;
        case DragMode::OcrSelect: {
            const OcrHit hit = nearestOcrPoint(x, y);
            if (hit.region >= 0) {
                m_ocrFocusRegion = hit.region;
                m_ocrFocusPos = hit.position;
            }
            break;
        }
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
            const bool lineLike = isLineLike(m_shapeKind);
            const bool largeEnough =
                lineLike
                    ? (std::hypot(x2 - x1, y2 - y1) >= 4.0f)
                    : (std::abs(x2 - x1) >= 3.0f && std::abs(y2 - y1) >= 3.0f);
            if (largeEnough) {
                Annotation annotation;
                annotation.kind = m_shapeKind;
                annotation.x1 = x1;
                annotation.y1 = y1;
                annotation.x2 = x2;
                annotation.y2 = y2;
                annotation.color = m_annotationColor;
                m_annotations.push_back(std::move(annotation));
                m_selectedAnnotation =
                    static_cast<int>(m_annotations.size()) - 1;
            }
            break;
        }
        case DragMode::MoveAnnotation:
            m_movingAnnotation = -1;
            break;
        case DragMode::ResizeAnnotation:
            m_resizeAnnotationHandle = -1;
            break;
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
            if (m_recordMenuOpen) {
                m_recordMenuOpen = false;
                InvalidateRect(m_hwnd, nullptr, FALSE);
                return;
            }
            if (m_shapeMenuOpen) {
                m_shapeMenuOpen = false;
                InvalidateRect(m_hwnd, nullptr, FALSE);
                return;
            }
            if (m_paletteOpen) {
                m_paletteOpen = false;
                InvalidateRect(m_hwnd, nullptr, FALSE);
                return;
            }
            hideOverlay();
            return;
        }
        if (key == VK_DELETE || key == VK_BACK) {
            deleteSelectedAnnotation();
            return;
        }
        if (ctrl && key == 'A' && m_ocrActive) {
            selectAllOcr();
            return;
        }
        if (key == VK_RETURN) {
            if (m_ocrActive && !selectedOcrText().empty()) {
                copyOcrText(true);
            }
            else if (m_hasSelection) {
                copySelection();
            }
            return;
        }
        if (ctrl && key == 'Z') {
            if (!m_annotations.empty()) {
                m_annotations.pop_back();
                if (m_selectedAnnotation >=
                    static_cast<int>(m_annotations.size()))
                {
                    m_selectedAnnotation =
                        static_cast<int>(m_annotations.size()) - 1;
                }
                clearOcrViewsOnly();
                InvalidateRect(m_hwnd, nullptr, FALSE);
            }
            return;
        }
        if (ctrl && key == 'C') {
            if (m_ocrActive) {
                copyOcrText(false);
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
        if (m_pressedButton >= 0 || hitButton(x, y) >= 0 ||
            (m_paletteOpen && pointInPalette(x, y)) ||
            (m_shapeMenuOpen && pointInShapeMenu(x, y)) ||
            (m_recordMenuOpen && pointInRecordMenu(x, y)))
        {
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
        if (m_tool == ButtonId::Text && pointInSelection(x, y) &&
            (m_selectedAnnotation < 0 ||
             m_selectedAnnotation >= static_cast<int>(m_annotations.size()) ||
             annotationHandleAt(
                 annotationBounds(m_annotations[static_cast<std::size_t>(
                     m_selectedAnnotation)]),
                 x, y) < 0))
        {
            SetCursor(
                LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_IBEAM)));
            return;
        }
        if (m_tool == ButtonId::Select) {
            const int handle = hitHandle(x, y);
            if (handle >= 0) {
                setHandleCursor(handle);
                return;
            }
        }
        if (m_selectedAnnotation >= 0 &&
            m_selectedAnnotation < static_cast<int>(m_annotations.size()))
        {
            const int annotationHandle = annotationHandleAt(
                annotationBounds(m_annotations[static_cast<std::size_t>(
                    m_selectedAnnotation)]),
                x, y);
            if (annotationHandle >= 0) {
                setHandleCursor(annotationHandle);
                return;
            }
        }
        if (m_tool == ButtonId::Select) {
            if (hitAnnotation(x, y) >= 0) {
                SetCursor(LoadCursorW(nullptr,
                                      reinterpret_cast<LPCWSTR>(IDC_SIZEALL)));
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
            else if (wParam == kTimerCaret && m_editHwnd) {
                m_editCaretVisible = !m_editCaretVisible;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_COMMAND:
            if (HIWORD(wParam) == EN_CHANGE &&
                reinterpret_cast<HWND>(lParam) == m_editHwnd)
            {
                m_editCaretVisible = true;
                SetTimer(m_hwnd, kTimerCaret, 500, nullptr);
                InvalidateRect(m_hwnd, nullptr, FALSE);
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
        case WM_LBUTTONDBLCLK: {
            const float x = static_cast<float>(GET_X_LPARAM(lParam));
            const float y = static_cast<float>(GET_Y_LPARAM(lParam));
            if (m_ocrActive) {
                const int region = ocrRegionAt(x, y);
                if (region >= 0) {
                    selectOcrLine(region);
                }
                else {
                    clearOcrSelection();
                    clearStatus();
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                if (GetCapture() == hwnd) {
                    ReleaseCapture();
                }
                m_dragMode = DragMode::None;
                return 0;
            }
            onMouseDown(x, y);
            return 0;
        }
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
    int m_selectedAnnotation = -1;
    int m_movingAnnotation = -1;
    int m_resizeAnnotationHandle = -1;
    D2D1_RECT_F m_dragAnnotationBounds{};
    Annotation m_dragAnnotation;
    D2D1_COLOR_F m_annotationColor = D2D1::ColorF(1.0f, 0.23f, 0.19f, 1.0f);
    bool m_paletteOpen = false;
    std::vector<PaletteSwatch> m_palette;
    D2D1_RECT_F m_paletteRect{};
    Annotation::Kind m_shapeKind = Annotation::Kind::Rectangle;
    bool m_shapeMenuOpen = false;
    std::vector<ShapeMenuItem> m_shapeMenu;
    D2D1_RECT_F m_shapeMenuRect{};
    int m_hoveredShapeItem = -1;
    bool m_recordMenuOpen = false;
    std::vector<RecordMenuItem> m_recordMenu;
    D2D1_RECT_F m_recordMenuRect{};
    int m_hoveredRecordItem = -1;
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
    D2D1_RECT_F m_editRect{};
    D2D1_COLOR_F m_editColor = D2D1::ColorF(1.0f, 0.23f, 0.19f, 1.0f);
    bool m_editCaretVisible = true;

    // OCR state.
    bool m_ocrActive = false;
    bool m_ocrBusy = false;
    int m_ocrEpoch = 0;
    std::mutex m_ocrMutex;
    std::optional<OcrOutcome> m_ocrOutcome;
    std::thread m_ocrThread;
    std::vector<OcrRegionView> m_ocrViews;
    std::string m_ocrResultText;
    int m_ocrAnchorRegion = -1;
    UINT32 m_ocrAnchorPos = 0;
    int m_ocrFocusRegion = -1;
    UINT32 m_ocrFocusPos = 0;
};
} // namespace

std::unique_ptr<ScreenshotOverlay> createScreenshotOverlay()
{
    auto overlay = std::make_unique<Win32ScreenshotOverlay>();
    return overlay;
}
} // namespace zenny::core
