#include "raven_overlays.h"

#include "../core/screen_snap.h"
#include "../core/screenshot.h"
#include "../core/scroll_stitcher.h"

#include <Raven.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace zenny::gui
{
namespace
{
constexpr float kPi = 3.14159265358979323846f;
constexpr float kUiTextSize = 14.0f;
constexpr float kSmallTextSize = 12.0f;

struct Rect
{
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;

    bool empty() const
    {
        return right <= left || bottom <= top;
    }
};

struct Point
{
    float x = 0.0f;
    float y = 0.0f;
};

struct Color
{
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
};

struct Annotation
{
    enum class Kind
    {
        Rectangle,
        Ellipse,
        Diamond,
        Arrow,
        Heart,
        Triangle,
        Line,
        Text,
    };

    Kind kind = Kind::Rectangle;
    float x1 = 0.0f;
    float y1 = 0.0f;
    float x2 = 0.0f;
    float y2 = 0.0f;
    std::string text;
    float fontSize = 20.0f;
    Color color = {1.0f, 0.23f, 0.19f, 1.0f};
};

struct ShapeDef
{
    Annotation::Kind kind;
    const char *zh;
    const char *en;
};

const std::vector<ShapeDef> &shapeDefs()
{
    static const std::vector<ShapeDef> defs = {
        {Annotation::Kind::Rectangle, "矩形", "Rectangle"},
        {Annotation::Kind::Ellipse, "椭圆", "Ellipse"},
        {Annotation::Kind::Diamond, "菱形", "Diamond"},
        {Annotation::Kind::Arrow, "箭头", "Arrow"},
        {Annotation::Kind::Heart, "心形", "Heart"},
        {Annotation::Kind::Triangle, "三角形", "Triangle"},
        {Annotation::Kind::Line, "直线", "Line"},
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

const std::vector<Color> &paletteColors()
{
    static const std::vector<Color> colors = {
        {1.0f, 0.23f, 0.19f, 1.0f},  {1.0f, 0.58f, 0.0f, 1.0f},
        {1.0f, 0.84f, 0.0f, 1.0f},   {0.20f, 0.80f, 0.35f, 1.0f},
        {0.10f, 0.75f, 0.80f, 1.0f}, {0.15f, 0.45f, 1.0f, 1.0f},
        {0.65f, 0.35f, 0.95f, 1.0f}, {1.0f, 0.40f, 0.70f, 1.0f},
        {1.0f, 1.0f, 1.0f, 1.0f},    {0.05f, 0.05f, 0.05f, 1.0f},
    };
    return colors;
}

struct PaletteSwatch
{
    Rect rect;
    Color color;
};

struct ShapeMenuItem
{
    Annotation::Kind kind = Annotation::Kind::Rectangle;
    std::string label;
    Rect rect;
    bool active = false;
};

struct RecordMenuItem
{
    core::RecordingFormat format = core::RecordingFormat::Gif;
    std::string label;
    Rect rect;
};

struct ToolButton
{
    int id = 0;
    std::string label;
    Rect rect;
    bool active = false;
};

struct OcrRegionView
{
    Rect box;
    std::string text;
    float fontSize = 20.0f;
    float layoutWidth = 1.0f;
    float layoutHeight = 1.0f;
    float scaleX = 1.0f;
    float scaleY = 1.0f;
    std::vector<std::size_t> boundaries;
    std::vector<float> prefixWidths;
};

struct OcrOutcome
{
    bool ok = false;
    core::ScreenshotOcrResult result;
    std::string error;
};

Rect normalizeRect(float x1, float y1, float x2, float y2)
{
    return Rect{std::min(x1, x2), std::min(y1, y2), std::max(x1, x2),
                std::max(y1, y2)};
}

Rect clampRect(const Rect &rect, float width, float height)
{
    const float left = std::clamp(rect.left, 0.0f, width);
    const float top = std::clamp(rect.top, 0.0f, height);
    const float right = std::clamp(rect.right, left, width);
    const float bottom = std::clamp(rect.bottom, top, height);
    return Rect{left, top, right, bottom};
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

std::size_t nextUtf8(std::string_view text, std::size_t index)
{
    if (index >= text.size()) {
        return text.size();
    }
    const unsigned char lead = static_cast<unsigned char>(text[index]);
    std::size_t length = 1;
    if ((lead & 0x80u) == 0) {
        length = 1;
    }
    else if ((lead & 0xE0u) == 0xC0u) {
        length = 2;
    }
    else if ((lead & 0xF0u) == 0xE0u) {
        length = 3;
    }
    else if ((lead & 0xF8u) == 0xF0u) {
        length = 4;
    }
    return std::min(text.size(), index + length);
}

std::size_t prevUtf8(std::string_view text, std::size_t index)
{
    if (index == 0 || text.empty()) {
        return 0;
    }
    std::size_t pos = std::min(index, text.size()) - 1;
    while (pos > 0 && (static_cast<unsigned char>(text[pos]) & 0xC0u) == 0x80u)
    {
        --pos;
    }
    return pos;
}

void appendUtf8(std::string &text, Ruint codepoint)
{
    if (codepoint == 0) {
        return;
    }
    if (codepoint <= 0x7Fu) {
        text.push_back(static_cast<char>(codepoint));
    }
    else if (codepoint <= 0x7FFu) {
        text.push_back(static_cast<char>(0xC0u | (codepoint >> 6)));
        text.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    }
    else if (codepoint <= 0xFFFFu) {
        text.push_back(static_cast<char>(0xE0u | (codepoint >> 12)));
        text.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
        text.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    }
    else if (codepoint <= 0x10FFFFu) {
        text.push_back(static_cast<char>(0xF0u | (codepoint >> 18)));
        text.push_back(static_cast<char>(0x80u | ((codepoint >> 12) & 0x3Fu)));
        text.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
        text.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    }
}

std::string trimmedWhitespace(std::string_view text)
{
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return {};
    }
    const std::size_t last = text.find_last_not_of(" \t\r\n");
    return std::string(text.substr(first, last - first + 1));
}

void measureText(const std::string &text, float size, float &width,
                 float &height)
{
    width = 0.0f;
    height = 0.0f;
    Rfont_measure_text(R_INVALID_ID, size, text.c_str(), &width, &height);
}

float measureTextWidth(const std::string &text, float size)
{
    float width = 0.0f;
    float height = 0.0f;
    measureText(text, size, width, height);
    return width;
}

void drawTextCentered(RPainter *painter, const std::string &text, float x,
                      float y, float width, float height, float size,
                      Color color)
{
    if (text.empty()) {
        return;
    }
    float textWidth = 0.0f;
    float textHeight = 0.0f;
    measureText(text, size, textWidth, textHeight);
    Rdraw_text(painter, R_INVALID_ID, size, x + (width - textWidth) * 0.5f,
               y + (height - textHeight) * 0.5f, text.c_str(), color.r, color.g,
               color.b, color.a);
}

void drawClosedPolyline(RPainter *painter, const std::vector<Point> &points,
                        float thickness, Color color)
{
    if (points.size() < 2) {
        return;
    }
    for (std::size_t i = 0; i < points.size(); ++i) {
        const Point &a = points[i];
        const Point &b = points[(i + 1) % points.size()];
        Rdraw_line(painter, a.x, a.y, b.x, b.y, thickness, color.r, color.g,
                   color.b, color.a);
    }
}

void drawAnnotation(RPainter *painter, const Annotation &annotation,
                    float offsetX, float offsetY)
{
    if (annotation.kind == Annotation::Kind::Text) {
        float width = 0.0f;
        float height = 0.0f;
        measureText(annotation.text, annotation.fontSize, width, height);
        (void)width;
        (void)height;
        if (!annotation.text.empty()) {
            Rdraw_text(painter, R_INVALID_ID, annotation.fontSize,
                       annotation.x1 + offsetX, annotation.y1 + offsetY,
                       annotation.text.c_str(), annotation.color.r,
                       annotation.color.g, annotation.color.b,
                       annotation.color.a);
        }
        return;
    }

    const Point start{annotation.x1 + offsetX, annotation.y1 + offsetY};
    const Point end{annotation.x2 + offsetX, annotation.y2 + offsetY};
    const Color color = annotation.color;
    constexpr float thickness = 3.0f;
    if (annotation.kind == Annotation::Kind::Line) {
        Rdraw_line(painter, start.x, start.y, end.x, end.y, thickness, color.r,
                   color.g, color.b, color.a);
        return;
    }
    if (annotation.kind == Annotation::Kind::Arrow) {
        Rdraw_line(painter, start.x, start.y, end.x, end.y, thickness, color.r,
                   color.g, color.b, color.a);
        const float angle = std::atan2(end.y - start.y, end.x - start.x);
        constexpr float length = 16.0f;
        constexpr float spread = 0.55f;
        const Point left{end.x - length * std::cos(angle - spread),
                         end.y - length * std::sin(angle - spread)};
        const Point right{end.x - length * std::cos(angle + spread),
                          end.y - length * std::sin(angle + spread)};
        Rdraw_line(painter, end.x, end.y, left.x, left.y, thickness, color.r,
                   color.g, color.b, color.a);
        Rdraw_line(painter, end.x, end.y, right.x, right.y, thickness, color.r,
                   color.g, color.b, color.a);
        return;
    }

    const Rect rect =
        normalizeRect(annotation.x1 + offsetX, annotation.y1 + offsetY,
                      annotation.x2 + offsetX, annotation.y2 + offsetY);
    const float left = rect.left;
    const float top = rect.top;
    const float right = rect.right;
    const float bottom = rect.bottom;
    const float centerX = (left + right) * 0.5f;
    const float centerY = (top + bottom) * 0.5f;
    const float width = right - left;
    const float height = bottom - top;
    if (annotation.kind == Annotation::Kind::Rectangle) {
        Rdraw_rect_outline(painter, left, top, width, height, 0.0f, thickness,
                           color.r, color.g, color.b, color.a);
        return;
    }
    if (annotation.kind == Annotation::Kind::Ellipse) {
        constexpr int segments = 72;
        std::vector<Point> points;
        points.reserve(segments);
        for (int i = 0; i < segments; ++i) {
            const float angle = 2.0f * kPi * static_cast<float>(i) /
                                static_cast<float>(segments);
            points.push_back({centerX + std::cos(angle) * width * 0.5f,
                              centerY + std::sin(angle) * height * 0.5f});
        }
        drawClosedPolyline(painter, points, thickness, color);
        return;
    }
    if (annotation.kind == Annotation::Kind::Diamond) {
        drawClosedPolyline(painter,
                           {{centerX, top},
                            {right, centerY},
                            {centerX, bottom},
                            {left, centerY}},
                           thickness, color);
        return;
    }
    if (annotation.kind == Annotation::Kind::Triangle) {
        drawClosedPolyline(painter,
                           {{centerX, top}, {right, bottom}, {left, bottom}},
                           thickness, color);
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
            const float t = 2.0f * kPi * static_cast<float>(i) /
                            static_cast<float>(sampleCount);
            const float sinT = std::sin(t);
            const float x = 16.0f * sinT * sinT * sinT;
            const float y = -(13.0f * std::cos(t) - 5.0f * std::cos(2.0f * t) -
                              2.0f * std::cos(3.0f * t) - std::cos(4.0f * t));
            raw.push_back({x, y});
            minX = std::min(minX, x);
            maxX = std::max(maxX, x);
            minY = std::min(minY, y);
            maxY = std::max(maxY, y);
        }
        const float spanX = std::max(maxX - minX, 0.0001f);
        const float spanY = std::max(maxY - minY, 0.0001f);
        std::vector<Point> points;
        points.reserve(sampleCount);
        for (const auto &p : raw) {
            points.push_back({left + (p.x - minX) / spanX * width,
                              top + (p.y - minY) / spanY * height});
        }
        drawClosedPolyline(painter, points, thickness, color);
    }
}

class ScreenshotState;

class RavenScreenshotOverlay final : public core::ScreenshotOverlay
{
public:
    RavenScreenshotOverlay();
    ~RavenScreenshotOverlay() override;

    void show(core::ScreenshotRequest request) override;
    void cancel() override;

private:
    std::shared_ptr<ScreenshotState> m_state;
};

class ScreenshotState final
    : public std::enable_shared_from_this<ScreenshotState>
{
public:
    void requestShow(core::ScreenshotRequest request)
    {
        {
            std::lock_guard lock(mutex);
            pendingRequest = std::move(request);
            pendingCancel = false;
        }
        postCommand();
    }

    void requestCancel()
    {
        {
            std::lock_guard lock(mutex);
            pendingRequest.reset();
            pendingCancel = true;
        }
        postCommand();
    }

private:
    friend class RavenScreenshotOverlay;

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
        LongShot,
        AskAi,
        Copy,
        Save,
        Close,
    };

    static void commandTaskEntry(void *data)
    {
        std::unique_ptr<std::shared_ptr<ScreenshotState>> holder(
            static_cast<std::shared_ptr<ScreenshotState> *>(data));
        if (holder && *holder) {
            (*holder)->drainCommands();
        }
    }

    static void cleanupTaskEntry(void *data)
    {
        std::unique_ptr<std::shared_ptr<ScreenshotState>> holder(
            static_cast<std::shared_ptr<ScreenshotState> *>(data));
        if (holder && *holder) {
            (*holder)->runCleanup();
        }
    }

    static void ocrTaskEntry(void *data)
    {
        struct Payload
        {
            std::shared_ptr<ScreenshotState> state;
            int epoch = 0;
        };

        std::unique_ptr<Payload> payload(static_cast<Payload *>(data));
        if (payload && payload->state) {
            payload->state->onOcrDone(payload->epoch);
        }
    }

    static void snapTaskEntry(void *data)
    {
        struct Payload
        {
            std::shared_ptr<ScreenshotState> state;
            int epoch = 0;
            std::vector<std::vector<core::ScreenRect>> elements;
        };

        std::unique_ptr<Payload> payload(static_cast<Payload *>(data));
        if (payload && payload->state) {
            payload->state->onSnapElements(payload->epoch,
                                           std::move(payload->elements));
        }
    }

    void postCommand()
    {
        auto *holder = new std::shared_ptr<ScreenshotState>(shared_from_this());
        Rtask_post(&ScreenshotState::commandTaskEntry, holder);
    }

    void postCleanup()
    {
        auto *holder = new std::shared_ptr<ScreenshotState>(shared_from_this());
        Rtask_post(&ScreenshotState::cleanupTaskEntry, holder);
    }

    void drainCommands()
    {
        std::optional<core::ScreenshotRequest> request;
        bool cancel = false;
        {
            std::lock_guard lock(mutex);
            if (pendingCancel) {
                cancel = true;
                pendingCancel = false;
                pendingRequest.reset();
            }
            else if (pendingRequest) {
                request = std::move(*pendingRequest);
                pendingRequest.reset();
            }
        }
        if (cancel) {
            if (longShotActive) {
                cancelLongShot();
            }
            else {
                hideOverlay();
            }
        }
        else if (request) {
            onShow(std::move(*request));
        }
    }

    void runCleanup()
    {
        for (const Rid rid : retiredWindows) {
            if (Rwindow_is_valid(rid)) {
                Rwindow_destroy(rid);
            }
        }
        retiredWindows.clear();
        for (const Rid rid : retiredTextures) {
            if (Rtexture_is_valid(rid)) {
                Rtexture_destroy(rid);
            }
        }
        retiredTextures.clear();
    }

    void invalidate()
    {
        if (window != R_INVALID_ID) {
            Rwindow_request_redraw(window);
        }
    }

    bool isChinese() const
    {
        return request.chinese;
    }

    std::string tr(const char *zh, const char *en) const
    {
        return isChinese() ? std::string(zh) : std::string(en);
    }

    static std::string pathToUtf8(const std::filesystem::path &path)
    {
        const auto u8 = path.u8string();
        return std::string(reinterpret_cast<const char *>(u8.data()),
                           u8.size());
    }

    // ---- lifecycle ----

    static int closeEntry(Rid, void *userData)
    {
        auto *self = static_cast<ScreenshotState *>(userData);
        if (self && self->showing) {
            self->hideOverlay();
        }
        return R_FALSE;
    }

    static void paintEntry(Rid, RPainter *painter, float width, float height,
                           void *userData)
    {
        auto *self = static_cast<ScreenshotState *>(userData);
        if (self && self->showing) {
            self->paint(painter, width, height);
        }
    }

    static int eventEntry(Rid, const REvent *event, void *userData)
    {
        auto *self = static_cast<ScreenshotState *>(userData);
        if (!self || !event) {
            return R_FALSE;
        }
        return self->handleEvent(event);
    }

    static void caretTimerEntry(Rid, void *userData)
    {
        auto *self = static_cast<ScreenshotState *>(userData);
        if (self && self->editActive) {
            self->caretVisible = !self->caretVisible;
            self->invalidate();
        }
    }

    static void statusTimerEntry(Rid, void *userData)
    {
        auto *self = static_cast<ScreenshotState *>(userData);
        if (self) {
            self->statusTimer = R_INVALID_ID;
            self->clearStatus();
            self->invalidate();
        }
    }

    void onShow(core::ScreenshotRequest newRequest)
    {
        if (longShotActive) {
            cancelLongShot();
        }
        if (showing) {
            hideOverlay(false);
        }
        if (newRequest.desktop.empty()) {
            return;
        }
        request = std::move(newRequest);
        desktopWidth = request.desktop.width;
        desktopHeight = request.desktop.height;
        selection = {};
        hasSelection = false;
        dragMode = DragMode::None;
        resizeHandle = -1;
        tool = ButtonId::Select;
        annotations.clear();
        selectedAnnotation = -1;
        movingAnnotation = -1;
        resizeAnnotationHandle = -1;
        dragAnnotationBounds = {};
        dragAnnotation = {};
        annotationColor = paletteColors().front();
        paletteOpen = false;
        palette.clear();
        paletteRect = {};
        shapeKind = Annotation::Kind::Rectangle;
        shapeMenuOpen = false;
        shapeMenu.clear();
        shapeMenuRect = {};
        hoveredShapeItem = -1;
        recordMenuOpen = false;
        recordMenu.clear();
        recordMenuRect = {};
        hoveredRecordItem = -1;
        buttons.clear();
        toolbarRect = {};
        hoveredButton = -1;
        pressedButton = -1;
        editActive = false;
        editText.clear();
        editRect = {};
        clearSnapState();
        clearOcrState();
        clearStatus();
        {
            std::lock_guard lock(ocrMutex);
            ocrOutcome.reset();
        }

        const std::size_t pixelCount =
            static_cast<std::size_t>(desktopWidth) * desktopHeight;
        std::vector<std::uint8_t> rgba(pixelCount * 4);
        const auto &bgra = request.desktop.pixels;
        for (std::size_t i = 0; i < pixelCount; ++i) {
            const std::size_t offset = i * 4;
            rgba[offset] = bgra[offset + 2];
            rgba[offset + 1] = bgra[offset + 1];
            rgba[offset + 2] = bgra[offset];
            rgba[offset + 3] = 255;
        }
        snapshotTexture = Rtexture_create_from_pixels(rgba.data(), desktopWidth,
                                                      desktopHeight);
        if (snapshotTexture != R_INVALID_ID) {
            Rtexture_set_filter(snapshotTexture, R_FILTER_NEAREST);
        }

        window =
            Rwindow_create("ZenVox Screenshot", desktopWidth, desktopHeight,
                           R_WINDOW_BORDERLESS | R_WINDOW_HIDDEN |
                               R_WINDOW_TOOL | R_WINDOW_PIXEL_EXACT);
        if (window == R_INVALID_ID) {
            if (snapshotTexture != R_INVALID_ID) {
                Rtexture_destroy(snapshotTexture);
                snapshotTexture = R_INVALID_ID;
            }
            if (request.onFinished) {
                auto callback = std::move(request.onFinished);
                request.onFinished = {};
                callback();
            }
            return;
        }
        Rwindow_set_clear_color(window, 0.0f, 0.0f, 0.0f, 1.0f);
        Rwindow_set_position(window, request.desktop.originX,
                             request.desktop.originY);
        Rwindow_set_close_callback(window, &ScreenshotState::closeEntry, this);
        widget = Rwidget_create(R_WIDGET_CUSTOM);
        Rwidget_set_focusable(widget, R_TRUE);
        Rwidget_set_cursor(widget, R_CURSOR_CROSSHAIR);
        Rcustom_set_paint_callback(widget, &ScreenshotState::paintEntry, this);
        Rwidget_set_event_callback(widget, &ScreenshotState::eventEntry, this);
        Rwindow_set_content(window, widget);
        showing = true;
        Rwindow_show(window);
        Rwindow_set_topmost(window, R_TRUE);
        Rwindow_focus(window);
        Rwidget_focus(widget);
        RNativeWindow native{};
        std::uintptr_t excludeWindow = 0;
        if (Rwindow_get_native_handle(window, &native)) {
            excludeWindow = native.window;
        }
        startSnapScan(excludeWindow);
        const core::ScreenMetrics metrics = core::cursorMonitorMetrics();
        if (metrics.cursorValid) {
            const float localX =
                static_cast<float>(metrics.cursorX - request.desktop.originX);
            const float localY =
                static_cast<float>(metrics.cursorY - request.desktop.originY);
            if (localX >= 0.0f && localY >= 0.0f &&
                localX < static_cast<float>(desktopWidth) &&
                localY < static_cast<float>(desktopHeight))
            {
                refreshSnapCandidates(localX, localY);
            }
        }
        invalidate();
    }

    void hideOverlay(bool finished = true)
    {
        if (!showing) {
            return;
        }
        endTextEdit();
        stopStatusTimer();
        clearSnapState();
        ++ocrEpoch;
        ocrActive = false;
        ocrBusy = false;
        ocrViews.clear();
        ocrResultText.clear();
        {
            std::lock_guard lock(ocrMutex);
            ocrOutcome.reset();
        }
        const Rid oldWindow = window;
        const Rid oldTexture = snapshotTexture;
        window = R_INVALID_ID;
        widget = R_INVALID_ID;
        snapshotTexture = R_INVALID_ID;
        if (oldWindow != R_INVALID_ID) {
            Rwindow_hide(oldWindow);
            retiredWindows.push_back(oldWindow);
        }
        if (oldTexture != R_INVALID_ID) {
            retiredTextures.push_back(oldTexture);
        }
        if (!retiredWindows.empty() || !retiredTextures.empty()) {
            postCleanup();
        }
        showing = false;
        dragMode = DragMode::None;
        pressedButton = -1;
        if (finished && request.onFinished) {
            auto callback = std::move(request.onFinished);
            request.onFinished = {};
            callback();
        }
    }

    void clearOcrState()
    {
        ++ocrEpoch;
        ocrActive = false;
        ocrBusy = false;
        ocrViews.clear();
        ocrResultText.clear();
        clearOcrSelection();
    }

    void clearOcrViewsOnly()
    {
        ++ocrEpoch;
        ocrActive = false;
        ocrBusy = false;
        ocrViews.clear();
        ocrResultText.clear();
        clearOcrSelection();
    }

    void clearOcrSelection()
    {
        ocrAnchorRegion = -1;
        ocrAnchorPos = 0;
        ocrFocusRegion = -1;
        ocrFocusPos = 0;
    }

    bool hasOcrSelection() const
    {
        return ocrAnchorRegion >= 0 && ocrFocusRegion >= 0 &&
               (ocrAnchorRegion != ocrFocusRegion ||
                ocrAnchorPos != ocrFocusPos);
    }

    void setStatus(std::string message, bool error)
    {
        status = std::move(message);
        statusError = error;
        stopStatusTimer();
        if (showing) {
            statusTimer = Rtimer_create(
                3.5, R_FALSE, &ScreenshotState::statusTimerEntry, this);
        }
        invalidate();
    }

    void clearStatus()
    {
        status.clear();
        statusError = false;
    }

    void stopStatusTimer()
    {
        if (statusTimer != R_INVALID_ID) {
            Rtimer_destroy(statusTimer);
            statusTimer = R_INVALID_ID;
        }
    }

    void startCaretTimer()
    {
        if (caretTimer == R_INVALID_ID) {
            caretTimer = Rtimer_create(0.5, R_TRUE,
                                       &ScreenshotState::caretTimerEntry, this);
        }
    }

    void stopCaretTimer()
    {
        if (caretTimer != R_INVALID_ID) {
            Rtimer_destroy(caretTimer);
            caretTimer = R_INVALID_ID;
        }
    }

    // ---- smart region snapping ----

    void cancelSnapScan()
    {
        if (snapCancelToken) {
            snapCancelToken->store(true, std::memory_order_relaxed);
            snapCancelToken.reset();
        }
    }

    void clearSnapState()
    {
        cancelSnapScan();
        ++snapEpoch;
        snapWindows.clear();
        hoverCandidates.clear();
        snapHoverRect.reset();
        snapLevel = 0;
        snapWindowOnly = false;
        snapHasMouse = false;
        snapWindowHandle = 0;
        autoClickCandidate = false;
    }

    void startSnapScan(std::uintptr_t excludeWindow)
    {
        cancelSnapScan();
        ++snapEpoch;
        snapWindows = core::enumerateSnapWindows(excludeWindow);
        for (auto &window : snapWindows) {
            window.elements.clear();
        }
        if (snapWindows.empty()) {
            return;
        }
        auto token = std::make_shared<std::atomic_bool>(false);
        snapCancelToken = token;
        const int epoch = snapEpoch;
        auto targets = snapWindows;
        auto self = shared_from_this();
        std::thread([self = std::move(self), targets = std::move(targets),
                     token, epoch]() mutable {
            auto elements = core::collectSnapElements(targets, *token);
            if (token->load(std::memory_order_relaxed)) {
                return;
            }
            struct Payload
            {
                std::shared_ptr<ScreenshotState> state;
                int epoch = 0;
                std::vector<std::vector<core::ScreenRect>> elements;
            };
            auto *payload = new Payload{self, epoch, std::move(elements)};
            Rtask_post(&ScreenshotState::snapTaskEntry, payload);
        }).detach();
    }

    void onSnapElements(int epoch,
                        std::vector<std::vector<core::ScreenRect>> elements)
    {
        if (epoch != snapEpoch || !showing ||
            elements.size() != snapWindows.size())
        {
            return;
        }
        for (std::size_t i = 0; i < snapWindows.size(); ++i) {
            snapWindows[i].elements = std::move(elements[i]);
        }
        if (!hasSelection && !editActive && dragMode == DragMode::None &&
            snapHasMouse)
        {
            refreshSnapCandidates(lastSnapMouseX, lastSnapMouseY);
        }
        invalidate();
    }

    static bool sameSnapRect(const Rect &a, const Rect &b)
    {
        return std::abs(a.left - b.left) < 0.5f &&
               std::abs(a.top - b.top) < 0.5f &&
               std::abs(a.right - b.right) < 0.5f &&
               std::abs(a.bottom - b.bottom) < 0.5f;
    }

    Rect absoluteToLocalRect(const core::ScreenRect &rect) const
    {
        const float left = static_cast<float>(rect.x - request.desktop.originX);
        const float top = static_cast<float>(rect.y - request.desktop.originY);
        const float right = left + static_cast<float>(rect.width);
        const float bottom = top + static_cast<float>(rect.height);
        return clampRect(Rect{left, top, right, bottom},
                         static_cast<float>(desktopWidth),
                         static_cast<float>(desktopHeight));
    }

    void refreshSnapCandidates(float x, float y)
    {
        lastSnapMouseX = x;
        lastSnapMouseY = y;
        snapHasMouse = true;
        const core::SnapWindow *windowUnder = nullptr;
        const int screenX =
            request.desktop.originX + static_cast<int>(std::lround(x));
        const int screenY =
            request.desktop.originY + static_cast<int>(std::lround(y));
        for (const auto &window : snapWindows) {
            if (screenX >= window.bounds.x && screenY >= window.bounds.y &&
                screenX < window.bounds.x + window.bounds.width &&
                screenY < window.bounds.y + window.bounds.height)
            {
                windowUnder = &window;
                break;
            }
        }
        if (!windowUnder) {
            hoverCandidates.clear();
            snapHoverRect.reset();
            snapLevel = 0;
            snapWindowHandle = 0;
            return;
        }
        if (snapWindowHandle != windowUnder->handle) {
            snapWindowHandle = windowUnder->handle;
            snapLevel = 0;
        }
        const Rect windowLocal = absoluteToLocalRect(windowUnder->bounds);
        if (snapWindowOnly) {
            hoverCandidates.clear();
            hoverCandidates.push_back(windowLocal);
            snapLevel = 0;
            snapHoverRect = windowLocal;
            return;
        }
        std::vector<Rect> elements;
        for (const auto &element : windowUnder->elements) {
            if (screenX >= element.x && screenY >= element.y &&
                screenX < element.x + element.width &&
                screenY < element.y + element.height)
            {
                const Rect local = absoluteToLocalRect(element);
                if (local.right - local.left >= 4.0f &&
                    local.bottom - local.top >= 4.0f)
                {
                    elements.push_back(local);
                }
            }
        }
        std::sort(
            elements.begin(), elements.end(), [](const Rect &a, const Rect &b) {
                const float areaA = (a.right - a.left) * (a.bottom - a.top);
                const float areaB = (b.right - b.left) * (b.bottom - b.top);
                if (std::abs(areaA - areaB) < 0.01f) {
                    return a.top < b.top;
                }
                return areaA < areaB;
            });
        std::vector<Rect> deduped;
        deduped.reserve(elements.size() + 1);
        for (const auto &element : elements) {
            bool duplicate = false;
            for (const auto &existing : deduped) {
                if (sameSnapRect(existing, element)) {
                    duplicate = true;
                    break;
                }
            }
            if (!duplicate && !sameSnapRect(element, windowLocal)) {
                deduped.push_back(element);
            }
        }
        bool windowAlreadyThere = false;
        for (const auto &existing : deduped) {
            if (sameSnapRect(existing, windowLocal)) {
                windowAlreadyThere = true;
                break;
            }
        }
        if (!windowAlreadyThere) {
            deduped.push_back(windowLocal);
        }
        hoverCandidates = std::move(deduped);
        if (hoverCandidates.empty()) {
            snapLevel = 0;
            snapHoverRect.reset();
            return;
        }
        snapLevel = std::clamp(snapLevel, 0,
                               static_cast<int>(hoverCandidates.size()) - 1);
        snapHoverRect = hoverCandidates[static_cast<std::size_t>(snapLevel)];
    }

    bool toggleSnapMode()
    {
        if (hasSelection || editActive || dragMode != DragMode::None) {
            return false;
        }
        snapWindowOnly = !snapWindowOnly;
        snapLevel = 0;
        if (snapHasMouse) {
            refreshSnapCandidates(lastSnapMouseX, lastSnapMouseY);
        }
        invalidate();
        return true;
    }

    bool cycleSnapLevel(int delta)
    {
        if (hasSelection || editActive || dragMode != DragMode::None ||
            snapWindowOnly || hoverCandidates.size() <= 1)
        {
            return false;
        }
        const int next = std::clamp(
            snapLevel + delta, 0, static_cast<int>(hoverCandidates.size()) - 1);
        if (next == snapLevel) {
            return false;
        }
        snapLevel = next;
        snapHoverRect = hoverCandidates[static_cast<std::size_t>(snapLevel)];
        invalidate();
        return true;
    }

    // ---- selection and annotations ----

    void setSelection(float x1, float y1, float x2, float y2)
    {
        Rect rect = clampRect(normalizeRect(x1, y1, x2, y2),
                              static_cast<float>(desktopWidth),
                              static_cast<float>(desktopHeight));
        selection = rect;
        hasSelection = (rect.right - rect.left) >= 3.0f &&
                       (rect.bottom - rect.top) >= 3.0f;
        if (!hasSelection) {
            selection = {};
        }
    }

    void clearSelectionContent()
    {
        annotations.clear();
        selectedAnnotation = -1;
        movingAnnotation = -1;
        resizeAnnotationHandle = -1;
    }

    void pickPaletteColor(int index)
    {
        if (index < 0 || index >= static_cast<int>(palette.size())) {
            paletteOpen = false;
            return;
        }
        annotationColor = palette[static_cast<std::size_t>(index)].color;
        if (selectedAnnotation >= 0 &&
            selectedAnnotation < static_cast<int>(annotations.size()))
        {
            annotations[static_cast<std::size_t>(selectedAnnotation)].color =
                annotationColor;
        }
        paletteOpen = false;
        invalidate();
    }

    void deleteSelectedAnnotation()
    {
        if (selectedAnnotation < 0 ||
            selectedAnnotation >= static_cast<int>(annotations.size()))
        {
            selectedAnnotation = -1;
            return;
        }
        annotations.erase(annotations.begin() + selectedAnnotation);
        selectedAnnotation = -1;
        resizeAnnotationHandle = -1;
        clearOcrViewsOnly();
        invalidate();
    }

    Point annotationHandlePoint(const Rect &bounds, int handle) const
    {
        switch (handle) {
        case 0:
            return {bounds.left, bounds.top};
        case 1:
            return {(bounds.left + bounds.right) * 0.5f, bounds.top};
        case 2:
            return {bounds.right, bounds.top};
        case 3:
            return {bounds.right, (bounds.top + bounds.bottom) * 0.5f};
        case 4:
            return {bounds.right, bounds.bottom};
        case 5:
            return {(bounds.left + bounds.right) * 0.5f, bounds.bottom};
        case 6:
            return {bounds.left, bounds.bottom};
        case 7:
            return {bounds.left, (bounds.top + bounds.bottom) * 0.5f};
        default:
            return {-1000.0f, -1000.0f};
        }
    }

    int annotationHandleAt(const Rect &bounds, float x, float y) const
    {
        for (int i = 0; i < 8; ++i) {
            const Point point = annotationHandlePoint(bounds, i);
            if (std::abs(x - point.x) <= 7.0f && std::abs(y - point.y) <= 7.0f)
            {
                return i;
            }
        }
        return -1;
    }

    float annotationTextWidth(const Annotation &annotation) const
    {
        if (annotation.text.empty()) {
            return 0.0f;
        }
        return measureTextWidth(annotation.text, annotation.fontSize);
    }

    Rect annotationBounds(const Annotation &annotation) const
    {
        if (annotation.kind != Annotation::Kind::Text) {
            return normalizeRect(annotation.x1, annotation.y1, annotation.x2,
                                 annotation.y2);
        }
        const float width = std::max(annotationTextWidth(annotation),
                                     annotation.fontSize * 0.6f);
        return Rect{annotation.x1, annotation.y1, annotation.x1 + width,
                    annotation.y1 + annotation.fontSize * 1.35f};
    }

    int hitAnnotation(float x, float y) const
    {
        for (int i = static_cast<int>(annotations.size()) - 1; i >= 0; --i) {
            const auto &annotation = annotations[static_cast<std::size_t>(i)];
            if (isLineLike(annotation.kind)) {
                if (pointSegmentDistance(x, y, annotation.x1, annotation.y1,
                                         annotation.x2, annotation.y2) <= 9.0f)
                {
                    return i;
                }
                continue;
            }
            const Rect bounds = annotationBounds(annotation);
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

    void updateAnnotationResize(float x, float y)
    {
        if (selectedAnnotation < 0 ||
            selectedAnnotation >= static_cast<int>(annotations.size()))
        {
            return;
        }
        const Rect original = dragAnnotationBounds;
        const float minSize =
            dragAnnotation.kind == Annotation::Kind::Text ? 8.0f : 1.0f;
        Rect rect = original;
        const float cx = std::clamp(x, selection.left, selection.right);
        const float cy = std::clamp(y, selection.top, selection.bottom);
        const int handle = resizeAnnotationHandle;
        if (handle == 0 || handle == 6 || handle == 7) {
            rect.left = std::clamp(cx, selection.left, rect.right - minSize);
        }
        if (handle == 2 || handle == 3 || handle == 4) {
            rect.right = std::clamp(cx, rect.left + minSize, selection.right);
        }
        if (handle == 0 || handle == 1 || handle == 2) {
            rect.top = std::clamp(cy, selection.top, rect.bottom - minSize);
        }
        if (handle == 4 || handle == 5 || handle == 6) {
            rect.bottom = std::clamp(cy, rect.top + minSize, selection.bottom);
        }

        Annotation updated = dragAnnotation;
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
                newLeft, selection.left,
                std::max(selection.left, selection.right - newWidth));
            newTop = std::clamp(
                newTop, selection.top,
                std::max(selection.top, selection.bottom - newHeight));
            updated.x1 = newLeft;
            updated.y1 = newTop;
        }
        annotations[static_cast<std::size_t>(selectedAnnotation)] =
            std::move(updated);
    }

    // ---- toolbar layout ----

    struct ViewBounds
    {
        float left = 0.0f;
        float top = 0.0f;
        float right = 0.0f;
        float bottom = 0.0f;
    };

    // The work area of the monitor containing the selection, in overlay-local
    // coordinates. It can be smaller than the virtual desktop when monitors
    // have different sizes, so the toolbar must stay inside this rectangle.
    ViewBounds visibleViewBounds() const
    {
        ViewBounds bounds{0.0f, 0.0f, static_cast<float>(desktopWidth),
                           static_cast<float>(desktopHeight)};
        if (bounds.right <= 0.0f || bounds.bottom <= 0.0f) {
            return bounds;
        }
        const float centerX =
            hasSelection ? (selection.left + selection.right) * 0.5f : 0.0f;
        const float centerY =
            hasSelection ? (selection.top + selection.bottom) * 0.5f : 0.0f;
        const core::ScreenRect monitor = core::monitorWorkAreaAt(
            request.desktop.originX + static_cast<int>(std::lround(centerX)),
            request.desktop.originY + static_cast<int>(std::lround(centerY)));
        if (monitor.width <= 0 || monitor.height <= 0) {
            return bounds;
        }
        const float left =
            static_cast<float>(monitor.x - request.desktop.originX);
        const float top =
            static_cast<float>(monitor.y - request.desktop.originY);
        const float right = left + static_cast<float>(monitor.width);
        const float bottom = top + static_cast<float>(monitor.height);
        const float clampedLeft = std::clamp(left, 0.0f, bounds.right);
        const float clampedTop = std::clamp(top, 0.0f, bounds.bottom);
        const float clampedRight = std::clamp(right, clampedLeft, bounds.right);
        const float clampedBottom = std::clamp(bottom, clampedTop, bounds.bottom);
        if (clampedRight - clampedLeft > 1.0f &&
            clampedBottom - clampedTop > 1.0f)
        {
            bounds = {clampedLeft, clampedTop, clampedRight, clampedBottom};
        }
        return bounds;
    }

    void layoutToolbar()
    {
        buttons.clear();
        toolbarRect = {};
        if (!hasSelection) {
            return;
        }

        struct ButtonDef
        {
            ButtonId id;
            std::string zh;
            std::string en;
        };

        const ShapeDef &shapeDef = shapeDefFor(shapeKind);
        const std::string shapeZh = std::string(shapeDef.zh) + " ▾";
        const std::string shapeEn = std::string(shapeDef.en) + " ▾";
        const std::vector<ButtonDef> defs = {
            {ButtonId::Select, "框选", "Select"},
            {ButtonId::Shape, shapeZh, shapeEn},
            {ButtonId::Text, "文字", "Text"},
            {ButtonId::Record, "录制 ▾", "Record ▾"},
            {ButtonId::Color, "颜色", "Color"},
            {ButtonId::Undo, "撤销", "Undo"},
            {ButtonId::Delete, "删除", "Delete"},
            {ButtonId::Ocr,
             ocrActive ? "复制文字" : (ocrBusy ? "识别中..." : "OCR"),
             ocrActive ? "Copy Text" : (ocrBusy ? "OCR..." : "OCR")},
            {ButtonId::LongShot, "长截图", "Long Shot"},
            {ButtonId::AskAi, "问 AI", "Ask AI"},
            {ButtonId::Copy, "复制", "Copy"},
            {ButtonId::Save, "保存", "Save"},
            {ButtonId::Close, "关闭", "Close"},
        };
        constexpr float gap = 4.0f;
        constexpr float padding = 6.0f;
        constexpr float height = 32.0f;
        float total = padding * 2.0f;
        std::vector<float> widths;
        widths.reserve(defs.size());
        for (const auto &def : defs) {
            const std::string label = isChinese() ? def.zh : def.en;
            float width = std::max(
                38.0f, std::ceil(measureTextWidth(label, kUiTextSize)) + 18.0f);
            if (def.id == ButtonId::Color) {
                width += 14.0f;
            }
            widths.push_back(width);
            total += width + gap;
        }
        total -= gap;
        const ViewBounds view = visibleViewBounds();
        const float screenLeft = view.left;
        const float screenTop = view.top;
        const float screenRight = view.right;
        const float screenBottom = view.bottom;
        const float barHeight = height + 12.0f;
        float barX = std::clamp(selection.left, screenLeft + 4.0f,
                                std::max(screenLeft + 4.0f,
                                         screenRight - total - 4.0f));
        float barY = selection.bottom + 10.0f;
        if (barY + barHeight > screenBottom - 4.0f) {
            barY = selection.top - 10.0f - barHeight;
        }
        barY = std::clamp(barY, screenTop + 4.0f,
                          std::max(screenTop + 4.0f,
                                   screenBottom - barHeight - 4.0f));
        toolbarRect = Rect{barX, barY, barX + total, barY + barHeight};
        float x = barX + padding;
        const float y = barY + 6.0f;
        for (std::size_t i = 0; i < defs.size(); ++i) {
            ToolButton button;
            button.id = static_cast<int>(defs[i].id);
            button.label = isChinese() ? defs[i].zh : defs[i].en;
            button.rect = Rect{x, y, x + widths[i], y + height};
            button.active =
                (static_cast<int>(tool) == button.id &&
                 (button.id == static_cast<int>(ButtonId::Select) ||
                  button.id == static_cast<int>(ButtonId::Shape) ||
                  button.id == static_cast<int>(ButtonId::Text))) ||
                (button.id == static_cast<int>(ButtonId::Record) &&
                 recordMenuOpen) ||
                (button.id == static_cast<int>(ButtonId::Color) &&
                 paletteOpen) ||
                (button.id == static_cast<int>(ButtonId::Ocr) && ocrActive);
            buttons.push_back(std::move(button));
            x += widths[i] + gap;
        }

        palette.clear();
        paletteRect = {};
        if (paletteOpen) {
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
                std::clamp(toolbarRect.left, screenLeft + 4.0f,
                           std::max(screenLeft + 4.0f,
                                    screenRight - paletteWidth - 4.0f));
            float paletteY = barY - paletteHeight - 6.0f;
            if (paletteY < screenTop + 4.0f) {
                paletteY = barY + barHeight + 6.0f;
            }
            paletteY = std::clamp(paletteY, screenTop + 4.0f,
                                  std::max(screenTop + 4.0f,
                                           screenBottom - paletteHeight - 4.0f));
            paletteRect = Rect{paletteX, paletteY, paletteX + paletteWidth,
                               paletteY + paletteHeight};
            for (std::size_t i = 0; i < colors.size(); ++i) {
                const float sx = paletteX + palettePadding +
                                 static_cast<float>(i) * (swatch + swatchGap);
                const float sy = paletteY + palettePadding;
                palette.push_back(
                    {Rect{sx, sy, sx + swatch, sy + swatch}, colors[i]});
            }
        }

        shapeMenu.clear();
        shapeMenuRect = {};
        if (shapeMenuOpen) {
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
                std::clamp(toolbarRect.left, screenLeft + 4.0f,
                           std::max(screenLeft + 4.0f,
                                    screenRight - menuWidth - 4.0f));
            float menuY = barY - menuHeight - 6.0f;
            if (menuY < screenTop + 4.0f) {
                menuY = barY + barHeight + 6.0f;
            }
            menuY = std::clamp(menuY, screenTop + 4.0f,
                               std::max(screenTop + 4.0f,
                                        screenBottom - menuHeight - 4.0f));
            shapeMenuRect =
                Rect{menuX, menuY, menuX + menuWidth, menuY + menuHeight};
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
                item.rect =
                    Rect{itemX, itemY, itemX + itemWidth, itemY + itemHeight};
                item.active = item.kind == shapeKind;
                shapeMenu.push_back(std::move(item));
            }
        }

        recordMenu.clear();
        recordMenuRect = {};
        if (recordMenuOpen) {
            struct RecordDef
            {
                core::RecordingFormat format;
                const char *zh;
                const char *en;
            };

            constexpr std::array<RecordDef, 2> recordDefs{{
                {core::RecordingFormat::Mp4, "录制 MP4", "Record MP4"},
                {core::RecordingFormat::Gif, "录制 GIF", "Record GIF"},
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
                std::clamp(toolbarRect.left, screenLeft + 4.0f,
                           std::max(screenLeft + 4.0f,
                                    screenRight - recordWidth - 4.0f));
            float menuY = barY - menuHeight - 6.0f;
            if (menuY < screenTop + 4.0f) {
                menuY = barY + barHeight + 6.0f;
            }
            menuY = std::clamp(menuY, screenTop + 4.0f,
                               std::max(screenTop + 4.0f,
                                        screenBottom - menuHeight - 4.0f));
            recordMenuRect =
                Rect{menuX, menuY, menuX + recordWidth, menuY + menuHeight};
            for (std::size_t i = 0; i < recordDefs.size(); ++i) {
                RecordMenuItem item;
                item.format = recordDefs[i].format;
                item.label = isChinese() ? recordDefs[i].zh : recordDefs[i].en;
                const float itemY =
                    menuY + recordPadding +
                    static_cast<float>(i) * (recordItemHeight + recordGap);
                item.rect = Rect{menuX + recordPadding, itemY,
                                 menuX + recordWidth - recordPadding,
                                 itemY + recordItemHeight};
                recordMenu.push_back(std::move(item));
            }
        }
    }

    int hitRecordMenu(float x, float y) const
    {
        for (std::size_t i = 0; i < recordMenu.size(); ++i) {
            const auto &rect = recordMenu[i].rect;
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
        return recordMenuOpen && x >= recordMenuRect.left &&
               x <= recordMenuRect.right && y >= recordMenuRect.top &&
               y <= recordMenuRect.bottom;
    }

    void startRecordingFormat(core::RecordingFormat format)
    {
        recordMenuOpen = false;
        if (!hasSelection || !request.startRecording) {
            invalidate();
            return;
        }
        const int left = std::clamp(
            static_cast<int>(std::round(selection.left)), 0, desktopWidth);
        const int top = std::clamp(static_cast<int>(std::round(selection.top)),
                                   0, desktopHeight);
        const int right = std::clamp(
            static_cast<int>(std::round(selection.right)), left, desktopWidth);
        const int bottom = std::clamp(
            static_cast<int>(std::round(selection.bottom)), top, desktopHeight);
        int width = right - left;
        int height = bottom - top;
        if (width < 2 || height < 2) {
            return;
        }
        width &= ~1;
        height &= ~1;
        const int absoluteX = request.desktop.originX + left;
        const int absoluteY = request.desktop.originY + top;
        auto callback = request.startRecording;
        hideOverlay();
        callback(absoluteX, absoluteY, width, height, format);
    }

    int hitShapeMenu(float x, float y) const
    {
        for (std::size_t i = 0; i < shapeMenu.size(); ++i) {
            const auto &rect = shapeMenu[i].rect;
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
        return shapeMenuOpen && x >= shapeMenuRect.left &&
               x <= shapeMenuRect.right && y >= shapeMenuRect.top &&
               y <= shapeMenuRect.bottom;
    }

    void selectShapeKind(Annotation::Kind kind)
    {
        shapeKind = kind;
        tool = ButtonId::Shape;
        shapeMenuOpen = false;
        hoveredShapeItem = -1;
        paletteOpen = false;
        clearOcrViewsOnly();
        invalidate();
    }

    int hitPalette(float x, float y) const
    {
        for (std::size_t i = 0; i < palette.size(); ++i) {
            const auto &rect = palette[i].rect;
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
        return paletteOpen && x >= paletteRect.left && x <= paletteRect.right &&
               y >= paletteRect.top && y <= paletteRect.bottom;
    }

    int hitButton(float x, float y) const
    {
        for (const auto &button : buttons) {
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
        return hasSelection && x >= selection.left && x <= selection.right &&
               y >= selection.top && y <= selection.bottom;
    }

    Point handlePoint(int handle) const
    {
        switch (handle) {
        case 0:
            return {selection.left, selection.top};
        case 1:
            return {(selection.left + selection.right) * 0.5f, selection.top};
        case 2:
            return {selection.right, selection.top};
        case 3:
            return {selection.right, (selection.top + selection.bottom) * 0.5f};
        case 4:
            return {selection.right, selection.bottom};
        case 5:
            return {(selection.left + selection.right) * 0.5f,
                    selection.bottom};
        case 6:
            return {selection.left, selection.bottom};
        case 7:
            return {selection.left, (selection.top + selection.bottom) * 0.5f};
        default:
            return {-1000.0f, -1000.0f};
        }
    }

    int hitHandle(float x, float y) const
    {
        if (!hasSelection) {
            return -1;
        }
        for (int i = 0; i < 8; ++i) {
            const Point point = handlePoint(i);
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
        if (!hasSelection || !pointInSelection(x, y)) {
            return;
        }
        endTextEdit();
        editX = x;
        editY = y;
        const int left = static_cast<int>(std::round(x));
        const int top = static_cast<int>(std::round(y));
        const int maxWidth =
            std::max(80, static_cast<int>(selection.right) - left - 4);
        const int width = std::min(
            260, std::max(140, std::min(maxWidth, desktopWidth - left)));
        const int height = 34;
        editRect = Rect{static_cast<float>(left), static_cast<float>(top),
                        static_cast<float>(left + width),
                        static_cast<float>(top + height)};
        editColor = annotationColor;
        editText.clear();
        editActive = true;
        caretVisible = true;
        selectedAnnotation = -1;
        startCaretTimer();
        invalidate();
    }

    std::string currentEditComposition() const
    {
        if (window == R_INVALID_ID) {
            return {};
        }
        int start = 0;
        int end = 0;
        const char *text = Rwindow_get_text_composition(window, &start, &end);
        if (!text) {
            return {};
        }
        return std::string(text);
    }

    void finishTextEdit()
    {
        editActive = false;
        editText.clear();
        editRect = {};
        stopCaretTimer();
    }

    void commitTextEdit()
    {
        if (!editActive) {
            return;
        }
        const std::string raw = trimmedWhitespace(editText);
        const float x = editX;
        const float y = editY;
        const Color color = editColor;
        finishTextEdit();
        if (!raw.empty()) {
            Annotation annotation;
            annotation.kind = Annotation::Kind::Text;
            annotation.x1 = x;
            annotation.y1 = y;
            annotation.text = raw;
            annotation.fontSize = 20.0f;
            annotation.color = color;
            annotations.push_back(std::move(annotation));
            selectedAnnotation = static_cast<int>(annotations.size()) - 1;
        }
        if (widget != R_INVALID_ID) {
            Rwidget_focus(widget);
        }
        invalidate();
    }

    void cancelTextEdit()
    {
        if (!editActive) {
            return;
        }
        finishTextEdit();
        if (widget != R_INVALID_ID) {
            Rwidget_focus(widget);
        }
        invalidate();
    }

    void endTextEdit()
    {
        if (!editActive) {
            return;
        }
        finishTextEdit();
    }

    // ---- OCR ----

    void startOcr()
    {
        if (!hasSelection || !request.recognizePng || ocrBusy) {
            return;
        }
        clearOcrViewsOnly();
        ocrBusy = true;
        clearStatus();
        const int x = static_cast<int>(std::round(selection.left));
        const int y = static_cast<int>(std::round(selection.top));
        const int width =
            static_cast<int>(std::round(selection.right - selection.left));
        const int height =
            static_cast<int>(std::round(selection.bottom - selection.top));
        const core::CapturedImage crop =
            core::cropImage(request.desktop, x, y, width, height);
        auto png = core::encodePng(crop);
        if (!png) {
            ocrBusy = false;
            setStatus(tr("OCR 失败：无法编码截图",
                         "OCR failed: cannot encode image") +
                          std::string(" (") + png.error() + ")",
                      true);
            return;
        }
        auto recognize = request.recognizePng;
        const int epoch = ocrEpoch;
        auto self = shared_from_this();
        std::thread([self = std::move(self), recognize = std::move(recognize),
                     png = std::move(*png), epoch]() mutable {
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
                std::lock_guard lock(self->ocrMutex);
                self->ocrOutcome = std::move(outcome);
            }
            struct Payload
            {
                std::shared_ptr<ScreenshotState> state;
                int epoch = 0;
            };
            auto *payload = new Payload{self, epoch};
            Rtask_post(&ScreenshotState::ocrTaskEntry, payload);
        }).detach();
        invalidate();
    }

    static std::size_t boundaryIndex(const OcrRegionView &view,
                                     std::size_t position)
    {
        auto it = std::lower_bound(view.boundaries.begin(),
                                   view.boundaries.end(), position);
        if (it == view.boundaries.end()) {
            return view.boundaries.empty() ? 0 : view.boundaries.size() - 1;
        }
        const std::size_t index =
            static_cast<std::size_t>(it - view.boundaries.begin());
        if (*it == position || index == 0) {
            return index;
        }
        return index - 1;
    }

    static bool mapOcrPointToPosition(const OcrRegionView &view, float x,
                                      float y, std::size_t &position)
    {
        (void)y;
        if (view.boundaries.empty() || view.prefixWidths.empty()) {
            return false;
        }
        const float localX =
            std::clamp((x - view.box.left) / std::max(view.scaleX, 0.0001f),
                       0.0f, view.layoutWidth);
        if (localX <= 0.0f) {
            position = view.boundaries.front();
            return true;
        }
        if (localX >= view.layoutWidth) {
            position = view.boundaries.back();
            return true;
        }
        const std::size_t intervals = view.boundaries.size() - 1;
        for (std::size_t i = 0; i < intervals; ++i) {
            const float left = view.prefixWidths[i];
            const float right = view.prefixWidths[i + 1];
            if (localX <= right || i + 1 == intervals) {
                if (localX - left < right - localX) {
                    position = view.boundaries[i];
                }
                else {
                    position = view.boundaries[i + 1];
                }
                return true;
            }
        }
        position = view.boundaries.back();
        return true;
    }

    void onOcrDone(int postedEpoch)
    {
        if (postedEpoch != ocrEpoch) {
            return;
        }
        std::optional<OcrOutcome> outcome;
        {
            std::lock_guard lock(ocrMutex);
            outcome = std::move(ocrOutcome);
            ocrOutcome.reset();
        }
        if (!showing || !outcome) {
            return;
        }
        ocrBusy = false;
        if (!outcome->ok) {
            ocrActive = false;
            setStatus(tr("OCR 失败：", "OCR failed: ") + outcome->error, true);
            return;
        }
        ocrResultText = outcome->result.text;
        ocrViews.clear();
        for (const auto &region : outcome->result.regions) {
            if (region.text.empty()) {
                continue;
            }
            OcrRegionView view;
            view.box = Rect{selection.left + region.x, selection.top + region.y,
                            selection.left + region.x + region.width,
                            selection.top + region.y + region.height};
            const float boxWidth =
                std::max(view.box.right - view.box.left, 1.0f);
            const float boxHeight =
                std::max(view.box.bottom - view.box.top, 1.0f);
            view.text = region.text;
            view.fontSize = std::clamp(region.height * 0.72f, 11.0f, 48.0f);
            float fullWidth = 0.0f;
            float fullHeight = 0.0f;
            measureText(view.text, view.fontSize, fullWidth, fullHeight);
            view.boundaries.push_back(0);
            view.prefixWidths.push_back(0.0f);
            float cumulative = 0.0f;
            std::size_t pos = 0;
            while (pos < view.text.size()) {
                const std::size_t next = nextUtf8(view.text, pos);
                const std::string cluster = view.text.substr(pos, next - pos);
                cumulative += measureTextWidth(cluster, view.fontSize);
                pos = next;
                view.boundaries.push_back(pos);
                view.prefixWidths.push_back(cumulative);
            }
            view.layoutWidth =
                std::max(cumulative > 0.0f ? cumulative : fullWidth, 1.0f);
            view.layoutHeight = std::max(
                fullHeight > 0.0f ? fullHeight : view.fontSize * 1.2f, 1.0f);
            view.scaleX = boxWidth / view.layoutWidth;
            view.scaleY = boxHeight / view.layoutHeight;
            ocrViews.push_back(std::move(view));
        }
        ocrActive = true;
        tool = ButtonId::Select;
        clearOcrSelection();
        clearStatus();
        invalidate();
    }

    int ocrRegionAt(float x, float y) const
    {
        for (std::size_t i = 0; i < ocrViews.size(); ++i) {
            const auto &box = ocrViews[i].box;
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
        std::size_t position = 0;
    };

    OcrHit nearestOcrPoint(float x, float y) const
    {
        if (ocrViews.empty()) {
            return {};
        }
        int best = -1;
        float bestDistance = std::numeric_limits<float>::max();
        for (std::size_t i = 0; i < ocrViews.size(); ++i) {
            const auto &box = ocrViews[i].box;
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
        mapOcrPointToPosition(ocrViews[static_cast<std::size_t>(best)], x, y,
                              hit.position);
        return hit;
    }

    bool ocrSelectionRangeFor(int region, std::size_t &start,
                              std::size_t &length) const
    {
        if (!hasOcrSelection() || region < 0 ||
            region >= static_cast<int>(ocrViews.size()))
        {
            return false;
        }
        int startRegion = ocrAnchorRegion;
        int endRegion = ocrFocusRegion;
        std::size_t startPos = ocrAnchorPos;
        std::size_t endPos = ocrFocusPos;
        if (endRegion < startRegion ||
            (endRegion == startRegion && endPos < startPos))
        {
            std::swap(startRegion, endRegion);
            std::swap(startPos, endPos);
        }
        if (region < startRegion || region > endRegion) {
            return false;
        }
        const auto &view = ocrViews[static_cast<std::size_t>(region)];
        const std::size_t textLength = view.text.size();
        if (startRegion == endRegion) {
            start = std::min(startPos, textLength);
            const std::size_t end = std::min(endPos, textLength);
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
        if (region < 0 || region >= static_cast<int>(ocrViews.size())) {
            return;
        }
        const auto &view = ocrViews[static_cast<std::size_t>(region)];
        ocrAnchorRegion = region;
        ocrAnchorPos = 0;
        ocrFocusRegion = region;
        ocrFocusPos = view.text.size();
        clearStatus();
        invalidate();
    }

    void selectAllOcr()
    {
        if (!ocrActive || ocrViews.empty()) {
            return;
        }
        ocrAnchorRegion = 0;
        ocrAnchorPos = 0;
        ocrFocusRegion = static_cast<int>(ocrViews.size()) - 1;
        ocrFocusPos = ocrViews.back().text.size();
        clearStatus();
        invalidate();
    }

    std::string selectedOcrText() const
    {
        if (!hasOcrSelection()) {
            return {};
        }
        int startRegion = ocrAnchorRegion;
        int endRegion = ocrFocusRegion;
        std::size_t startPos = ocrAnchorPos;
        std::size_t endPos = ocrFocusPos;
        if (endRegion < startRegion ||
            (endRegion == startRegion && endPos < startPos))
        {
            std::swap(startRegion, endRegion);
            std::swap(startPos, endPos);
        }
        std::string result;
        for (int region = startRegion;
             region <= endRegion && region < static_cast<int>(ocrViews.size());
             ++region)
        {
            const auto &view = ocrViews[static_cast<std::size_t>(region)];
            const std::size_t textLength = view.text.size();
            std::size_t start = region == startRegion ? startPos : 0;
            std::size_t end = region == endRegion ? endPos : textLength;
            start = std::min(start, textLength);
            end = std::min(end, textLength);
            if (end <= start) {
                continue;
            }
            if (!result.empty()) {
                result.push_back('\n');
            }
            result += view.text.substr(start, end - start);
        }
        return result;
    }

    void copyOcrText(bool closeAfter)
    {
        std::string text = selectedOcrText();
        if (text.empty()) {
            text = ocrResultText;
        }
        if (text.empty()) {
            setStatus(tr("没有可复制的文字", "No text to copy"), true);
            return;
        }
        if (auto copied = core::setClipboardText(text); !copied) {
            setStatus(tr("复制文字失败：", "Copy text failed: ") +
                          copied.error(),
                      true);
            return;
        }
        if (closeAfter) {
            if (request.notify) {
                request.notify(isChinese() ? "OCR 文字已复制到剪贴板"
                                           : "OCR text copied to clipboard",
                               false);
            }
            hideOverlay();
            return;
        }
        setStatus(tr("已复制选中文字", "Selected text copied"), false);
    }

    // ---- composite output ----

    core::CapturedImage renderSelectionImage()
    {
        core::CapturedImage result;
        if (!hasSelection || request.desktop.empty()) {
            return result;
        }
        const int left = std::clamp(
            static_cast<int>(std::round(selection.left)), 0, desktopWidth);
        const int top = std::clamp(static_cast<int>(std::round(selection.top)),
                                   0, desktopHeight);
        const int right = std::clamp(
            static_cast<int>(std::round(selection.right)), left, desktopWidth);
        const int bottom = std::clamp(
            static_cast<int>(std::round(selection.bottom)), top, desktopHeight);
        const int width = right - left;
        const int height = bottom - top;
        if (width <= 0 || height <= 0) {
            return result;
        }
        if (annotations.empty()) {
            return core::cropImage(request.desktop, left, top, width, height);
        }

        const core::CapturedImage crop =
            core::cropImage(request.desktop, left, top, width, height);
        if (crop.empty()) {
            return result;
        }
        const std::size_t pixelCount = static_cast<std::size_t>(width) * height;
        std::vector<std::uint8_t> rgba(pixelCount * 4);
        for (std::size_t i = 0; i < pixelCount; ++i) {
            const std::size_t offset = i * 4;
            rgba[offset] = crop.pixels[offset + 2];
            rgba[offset + 1] = crop.pixels[offset + 1];
            rgba[offset + 2] = crop.pixels[offset];
            rgba[offset + 3] = 255;
        }
        const Rid texture =
            Rtexture_create_from_pixels(rgba.data(), width, height);
        if (texture == R_INVALID_ID) {
            return result;
        }
        Rtexture_set_filter(texture, R_FILTER_NEAREST);

        struct OffscreenPaint
        {
            Rid texture = R_INVALID_ID;
            const std::vector<Annotation> *annotations = nullptr;
            float offsetX = 0.0f;
            float offsetY = 0.0f;
        };

        OffscreenPaint paintData{texture, &annotations,
                                 -static_cast<float>(left),
                                 -static_cast<float>(top)};
        auto paintOffscreen = [](Rid, RPainter *painter, float w, float h,
                                 void *userData) {
            auto *data = static_cast<OffscreenPaint *>(userData);
            if (!data) {
                return;
            }
            if (data->texture != R_INVALID_ID) {
                Rdraw_image(painter, data->texture, 0.0f, 0.0f, w, h, 1.0f,
                            1.0f, 1.0f, 1.0f);
            }
            if (data->annotations) {
                for (const auto &annotation : *data->annotations) {
                    drawAnnotation(painter, annotation, data->offsetX,
                                   data->offsetY);
                }
            }
        };

        const Rid offscreenWindow = Rwindow_create(
            "ZenVox Screenshot Render", width, height,
            R_WINDOW_BORDERLESS | R_WINDOW_HIDDEN | R_WINDOW_PIXEL_EXACT);
        if (offscreenWindow == R_INVALID_ID) {
            Rtexture_destroy(texture);
            return result;
        }
        const Rid offscreenWidget = Rwidget_create(R_WIDGET_CUSTOM);
        Rcustom_set_paint_callback(offscreenWidget, paintOffscreen, &paintData);
        Rwindow_set_content(offscreenWindow, offscreenWidget);
        int capturedWidth = 0;
        int capturedHeight = 0;
        std::uint8_t *pixels =
            Rwindow_capture(offscreenWindow, &capturedWidth, &capturedHeight);
        Rwindow_destroy(offscreenWindow);
        Rtexture_destroy(texture);
        if (!pixels || capturedWidth <= 0 || capturedHeight <= 0) {
            if (pixels) {
                Rpixels_free(pixels);
            }
            return result;
        }
        result.width = capturedWidth;
        result.height = capturedHeight;
        result.stride = capturedWidth * 4;
        result.pixels.resize(static_cast<std::size_t>(result.stride) *
                             static_cast<std::size_t>(capturedHeight));
        for (int row = 0; row < capturedHeight; ++row) {
            for (int col = 0; col < capturedWidth; ++col) {
                const std::size_t src =
                    (static_cast<std::size_t>(row) * capturedWidth + col) * 4;
                const std::size_t dst =
                    static_cast<std::size_t>(row) * result.stride +
                    static_cast<std::size_t>(col) * 4;
                result.pixels[dst] = pixels[src + 2];
                result.pixels[dst + 1] = pixels[src + 1];
                result.pixels[dst + 2] = pixels[src];
                result.pixels[dst + 3] = 255;
            }
        }
        Rpixels_free(pixels);
        return result;
    }

    void copySelection()
    {
        auto image = renderSelectionImage();
        if (image.empty()) {
            setStatus(tr("没有可复制的区域", "No selection to copy"), true);
            return;
        }
        if (auto copied = core::setClipboardImage(image); !copied) {
            setStatus(tr("复制失败：", "Copy failed: ") + copied.error(), true);
            return;
        }
        if (request.notify) {
            request.notify(isChinese() ? "截图已复制到剪贴板"
                                       : "Screenshot copied to clipboard",
                           false);
        }
        hideOverlay();
    }

    void saveSelection()
    {
        auto image = renderSelectionImage();
        if (image.empty()) {
            setStatus(tr("没有可保存的区域", "No selection to save"), true);
            return;
        }
        auto saved = core::saveScreenshotWithDialog(
            image, request.saveFormat,
            isChinese() ? "保存截图" : "Save Screenshot");
        if (!saved) {
            setStatus(tr("保存失败：", "Save failed: ") + saved.error(), true);
            return;
        }
        if (!saved->has_value()) {
            return;
        }
        std::string path = pathToUtf8(**saved);
        if (request.notify) {
            request.notify(
                (isChinese() ? "截图已保存：" : "Screenshot saved: ") + path,
                false);
        }
        hideOverlay();
    }

    void askAi()
    {
        auto image = renderSelectionImage();
        if (image.empty()) {
            setStatus(tr("没有可提问的区域", "No selection to ask about"),
                      true);
            return;
        }
        auto png = core::encodePng(image);
        if (!png) {
            setStatus(tr("编码失败：", "Encode failed: ") + png.error(), true);
            return;
        }
        if (!request.askAi) {
            setStatus(tr("AI 提问不可用", "AI query is unavailable"), true);
            return;
        }
        request.askAi(core::base64Encode(png->data(), png->size()));
        hideOverlay();
    }

    void executeButton(int id)
    {
        switch (static_cast<ButtonId>(id)) {
        case ButtonId::Select:
            tool = ButtonId::Select;
            paletteOpen = false;
            shapeMenuOpen = false;
            recordMenuOpen = false;
            if (ocrActive) {
                clearOcrViewsOnly();
            }
            break;
        case ButtonId::Shape:
            tool = ButtonId::Shape;
            paletteOpen = false;
            recordMenuOpen = false;
            shapeMenuOpen = !shapeMenuOpen;
            hoveredShapeItem = -1;
            clearOcrViewsOnly();
            break;
        case ButtonId::Text:
            tool = ButtonId::Text;
            paletteOpen = false;
            shapeMenuOpen = false;
            recordMenuOpen = false;
            clearOcrViewsOnly();
            break;
        case ButtonId::Record:
            paletteOpen = false;
            shapeMenuOpen = false;
            recordMenuOpen = !recordMenuOpen;
            hoveredRecordItem = -1;
            clearOcrViewsOnly();
            break;
        case ButtonId::Color:
            shapeMenuOpen = false;
            recordMenuOpen = false;
            paletteOpen = !paletteOpen;
            break;
        case ButtonId::Undo:
            if (!annotations.empty()) {
                annotations.pop_back();
                if (selectedAnnotation >= static_cast<int>(annotations.size()))
                {
                    selectedAnnotation =
                        static_cast<int>(annotations.size()) - 1;
                }
            }
            clearOcrViewsOnly();
            break;
        case ButtonId::Delete:
            deleteSelectedAnnotation();
            return;
        case ButtonId::Ocr:
            if (ocrActive) {
                copyOcrText(true);
                return;
            }
            if (ocrBusy) {
                return;
            }
            shapeMenuOpen = false;
            startOcr();
            return;
        case ButtonId::LongShot:
            startLongShot();
            return;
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
        invalidate();
    }

    // ---- long screenshot ----

    struct LongBarRects
    {
        Rect copy;
        Rect save;
        Rect cancel;
    };

    LongBarRects longBarRects() const
    {
        const float scale = longScale;
        const float width = 420.0f * scale;
        const float height = 44.0f * scale;
        const float pad = 12.0f * scale;
        const float gap = 6.0f * scale;
        const float buttonWidth = 56.0f * scale;
        const float buttonHeight = 28.0f * scale;
        const float y = (height - buttonHeight) * 0.5f;
        LongBarRects rects;
        rects.cancel =
            Rect{width - pad - buttonWidth, y, width - pad, y + buttonHeight};
        rects.save = Rect{rects.cancel.left - gap - buttonWidth, y,
                          rects.cancel.left - gap, y + buttonHeight};
        rects.copy = Rect{rects.save.left - gap - buttonWidth, y,
                          rects.save.left - gap, y + buttonHeight};
        return rects;
    }

    static void longBorderPaintEntry(Rid, RPainter *painter, float width,
                                     float height, void *)
    {
        constexpr float r = 0.15f;
        constexpr float g = 0.45f;
        constexpr float b = 1.0f;
        Rdraw_rect(painter, 0.0f, 0.0f, width, 2.0f, 0.0f, r, g, b, 1.0f);
        Rdraw_rect(painter, 0.0f, height - 2.0f, width, 2.0f, 0.0f, r, g, b,
                   1.0f);
        Rdraw_rect(painter, 0.0f, 2.0f, 2.0f, height - 4.0f, 0.0f, r, g, b,
                   1.0f);
        Rdraw_rect(painter, width - 2.0f, 2.0f, 2.0f, height - 4.0f, 0.0f, r, g,
                   b, 1.0f);
    }

    static void longBarPaintEntry(Rid, RPainter *painter, float width,
                                  float height, void *userData)
    {
        auto *self = static_cast<ScreenshotState *>(userData);
        if (self) {
            self->paintLongBar(painter, width, height);
        }
    }

    static int longBarEventEntry(Rid, const REvent *event, void *userData)
    {
        auto *self = static_cast<ScreenshotState *>(userData);
        if (!self || !event || !self->longShotActive) {
            return R_FALSE;
        }
        self->handleLongBarEvent(event);
        return R_TRUE;
    }

    static void longTimerEntry(Rid, void *userData)
    {
        auto *self = static_cast<ScreenshotState *>(userData);
        if (self) {
            self->captureLongShotFrame();
        }
    }

    void paintLongBar(RPainter *painter, float width, float height)
    {
        const float scale = longScale;
        Rdraw_rect(painter, 0.0f, 0.0f, width, height, 10.0f * scale, 0.11f,
                   0.11f, 0.13f, 0.96f);
        Rdraw_rect_outline(painter, 0.0f, 0.0f, width, height, 10.0f * scale,
                           1.0f * scale, 0.28f, 0.28f, 0.32f, 0.96f);
        const LongBarRects rects = longBarRects();
        const float pad = 12.0f * scale;
        const float gap = 6.0f * scale;
        const float statusWidth = std::max(0.0f, rects.copy.left - gap - pad);
        std::string status;
        if (!longError.empty()) {
            status = longError;
        }
        else {
            status = tr("请滚动页面", "Scroll the page") + " · " +
                     std::to_string(longStitcher.stitchedFrames()) +
                     tr(" 帧", " frames") + " · " +
                     std::to_string(longStitcher.totalHeight()) + "px";
        }
        const float statusSize = 14.0f * scale;
        float statusTextWidth = 0.0f;
        float statusTextHeight = 0.0f;
        measureText(status, statusSize, statusTextWidth, statusTextHeight);
        if (statusWidth > 0.0f) {
            Rdraw_push_clip_rect(painter, pad, 0.0f, statusWidth, height);
            if (longError.empty()) {
                Rdraw_text(painter, R_INVALID_ID, statusSize, pad,
                           (height - statusTextHeight) * 0.5f, status.c_str(),
                           0.92f, 0.92f, 0.94f, 1.0f);
            }
            else {
                Rdraw_text(painter, R_INVALID_ID, statusSize, pad,
                           (height - statusTextHeight) * 0.5f, status.c_str(),
                           1.0f, 0.62f, 0.62f, 1.0f);
            }
            Rdraw_pop_clip_rect(painter);
        }
        const auto drawButton = [&](const Rect &rect, const std::string &label,
                                    bool hovered, float baseR, float baseG,
                                    float baseB) {
            const float boost = hovered ? 0.14f : 0.0f;
            Rdraw_rect(painter, rect.left, rect.top, rect.right - rect.left,
                       rect.bottom - rect.top, 5.0f * scale, baseR + boost,
                       baseG + boost, baseB + boost, 1.0f);
            drawTextCentered(painter, label, rect.left, rect.top,
                             rect.right - rect.left, rect.bottom - rect.top,
                             13.0f * scale, {1.0f, 1.0f, 1.0f, 1.0f});
        };
        drawButton(rects.copy, tr("复制", "Copy"), longHoverCopy, 0.15f, 0.42f,
                   0.9f);
        drawButton(rects.save, tr("保存", "Save"), longHoverSave, 0.15f, 0.42f,
                   0.9f);
        drawButton(rects.cancel, tr("取消", "Cancel"), longHoverCancel, 0.3f,
                   0.3f, 0.34f);
    }

    static bool rectContains(const Rect &rect, float x, float y)
    {
        return x >= rect.left && x <= rect.right && y >= rect.top &&
               y <= rect.bottom;
    }

    void handleLongBarEvent(const REvent *event)
    {
        const LongBarRects rects = longBarRects();
        if (event->type == R_EVENT_MOUSE_MOVE) {
            const bool copyHover = rectContains(rects.copy, event->x, event->y);
            const bool saveHover = rectContains(rects.save, event->x, event->y);
            const bool cancelHover =
                rectContains(rects.cancel, event->x, event->y);
            if (copyHover != longHoverCopy || saveHover != longHoverSave ||
                cancelHover != longHoverCancel)
            {
                longHoverCopy = copyHover;
                longHoverSave = saveHover;
                longHoverCancel = cancelHover;
                if (longBarWindow != R_INVALID_ID) {
                    Rwindow_request_redraw(longBarWindow);
                }
            }
            if (longBarWidget != R_INVALID_ID) {
                Rwidget_set_cursor(longBarWidget,
                                   (copyHover || saveHover || cancelHover)
                                       ? R_CURSOR_HAND
                                       : R_CURSOR_ARROW);
            }
            return;
        }
        if (event->type == R_EVENT_MOUSE_DOWN && event->button == R_MOUSE_LEFT)
        {
            if (rectContains(rects.copy, event->x, event->y)) {
                finishLongShot(true, false);
            }
            else if (rectContains(rects.save, event->x, event->y)) {
                finishLongShot(false, true);
            }
            else if (rectContains(rects.cancel, event->x, event->y)) {
                cancelLongShot();
            }
        }
    }

    void startLongShot()
    {
        if (!hasSelection || request.desktop.empty()) {
            return;
        }
        const int left = std::clamp(
            static_cast<int>(std::round(selection.left)), 0, desktopWidth);
        const int top = std::clamp(static_cast<int>(std::round(selection.top)),
                                   0, desktopHeight);
        const int right = std::clamp(
            static_cast<int>(std::round(selection.right)), left, desktopWidth);
        const int bottom = std::clamp(
            static_cast<int>(std::round(selection.bottom)), top, desktopHeight);
        const int width = right - left;
        const int height = bottom - top;
        if (width < 16 || height < 16) {
            setStatus(tr("选区太小，无法长截图", "Selection is too small"),
                      true);
            return;
        }
        // Discard any Escape press latched before long screenshot started.
        (void)core::escapeKeyDown();
        const core::CapturedImage first =
            core::cropImage(request.desktop, left, top, width, height);
        if (!longStitcher.start(first)) {
            setStatus(tr("无法开始长截图", "Cannot start long screenshot"),
                      true);
            return;
        }
        longRegion =
            core::ScreenRect{request.desktop.originX + left,
                             request.desktop.originY + top, width, height};
        const core::ScreenMetrics metrics = core::cursorMonitorMetrics();
        longScale = metrics.scale > 0.0f ? metrics.scale : 1.0f;
        hideOverlay(false);
        longShotActive = true;
        longError.clear();
        longHoverCopy = false;
        longHoverSave = false;
        longHoverCancel = false;

        longBorderWindow = Rwindow_create(
            "ZenVox Long Screenshot", width + 4, height + 4,
            R_WINDOW_BORDERLESS | R_WINDOW_HIDDEN | R_WINDOW_TRANSPARENT |
                R_WINDOW_TOOL | R_WINDOW_CLICK_THROUGH | R_WINDOW_NO_ACTIVATE |
                R_WINDOW_PIXEL_EXACT);
        if (longBorderWindow != R_INVALID_ID) {
            Rwindow_set_clear_color(longBorderWindow, 0.0f, 0.0f, 0.0f, 0.0f);
            Rwindow_set_position(longBorderWindow, longRegion.x - 2,
                                 longRegion.y - 2);
            longBorderWidget = Rwidget_create(R_WIDGET_CUSTOM);
            Rcustom_set_paint_callback(
                longBorderWidget, &ScreenshotState::longBorderPaintEntry, this);
            Rwindow_set_content(longBorderWindow, longBorderWidget);
            Rwindow_show(longBorderWindow);
            Rwindow_set_topmost(longBorderWindow, R_TRUE);
        }

        const int barWidth = static_cast<int>(std::lround(420.0f * longScale));
        const int barHeight = static_cast<int>(std::lround(44.0f * longScale));
        core::ScreenRect bounds = core::monitorWorkAreaAt(
            longRegion.x + longRegion.width / 2,
            longRegion.y + longRegion.height / 2);
        if (bounds.width <= 0 || bounds.height <= 0) {
            bounds = core::virtualScreenBounds();
        }
        const int screenX = bounds.width > 0 ? bounds.x : 0;
        const int screenY = bounds.height > 0 ? bounds.y : 0;
        const int screenWidth = bounds.width > 0 ? bounds.width : 4000;
        const int screenHeight = bounds.height > 0 ? bounds.height : 3000;
        const int gap = static_cast<int>(std::lround(10.0f * longScale));
        int barX =
            std::clamp(longRegion.x, screenX,
                       std::max(screenX, screenX + screenWidth - barWidth));
        int barY = longRegion.y - barHeight - gap;
        if (bounds.height > 0 && barY < screenY) {
            barY = longRegion.y + longRegion.height + gap;
        }
        barY =
            std::clamp(barY, screenY,
                       std::max(screenY, screenY + screenHeight - barHeight));
        longBarWindow = Rwindow_create(
            "ZenVox Long Screenshot Bar", barWidth, barHeight,
            R_WINDOW_BORDERLESS | R_WINDOW_HIDDEN | R_WINDOW_TOOL |
                R_WINDOW_NO_ACTIVATE | R_WINDOW_PIXEL_EXACT);
        if (longBarWindow != R_INVALID_ID) {
            Rwindow_set_position(longBarWindow, barX, barY);
            longBarWidget = Rwidget_create(R_WIDGET_CUSTOM);
            Rcustom_set_paint_callback(
                longBarWidget, &ScreenshotState::longBarPaintEntry, this);
            Rwidget_set_event_callback(
                longBarWidget, &ScreenshotState::longBarEventEntry, this);
            Rwidget_set_cursor(longBarWidget, R_CURSOR_ARROW);
            Rwindow_set_content(longBarWindow, longBarWidget);
            Rwindow_show(longBarWindow);
            Rwindow_set_topmost(longBarWindow, R_TRUE);
        }
        longTimer =
            Rtimer_create(0.16, R_TRUE, &ScreenshotState::longTimerEntry, this);
    }

    void stopLongShotWindows()
    {
        if (longTimer != R_INVALID_ID) {
            Rtimer_destroy(longTimer);
            longTimer = R_INVALID_ID;
        }
        if (longBarWindow != R_INVALID_ID) {
            Rwindow_destroy(longBarWindow);
            longBarWindow = R_INVALID_ID;
            longBarWidget = R_INVALID_ID;
        }
        if (longBorderWindow != R_INVALID_ID) {
            Rwindow_destroy(longBorderWindow);
            longBorderWindow = R_INVALID_ID;
            longBorderWidget = R_INVALID_ID;
        }
        longStitcher = core::ScrollStitcher{};
        longHoverCopy = false;
        longHoverSave = false;
        longHoverCancel = false;
        longError.clear();
    }

    void finishLongShot(bool copy, bool save)
    {
        if (!longShotActive) {
            return;
        }
        const core::CapturedImage image = longStitcher.snapshot();
        if (image.empty()) {
            longError = tr("长截图失败：没有可用内容",
                           "Long screenshot failed: empty image");
            if (longBarWindow != R_INVALID_ID) {
                Rwindow_request_redraw(longBarWindow);
            }
            return;
        }
        std::string message;
        if (copy) {
            auto copied = core::setClipboardImage(image);
            if (!copied) {
                longError = tr("复制失败：", "Copy failed: ") + copied.error();
                if (longBarWindow != R_INVALID_ID) {
                    Rwindow_request_redraw(longBarWindow);
                }
                return;
            }
            message = isChinese() ? "长截图已复制到剪贴板"
                                  : "Long screenshot copied to clipboard";
        }
        else if (save) {
            longDialogOpen = true;
            auto saved = core::saveScreenshotWithDialog(
                image, request.saveFormat,
                isChinese() ? "保存长截图" : "Save Long Screenshot");
            longDialogOpen = false;
            if (!saved) {
                longError = tr("保存失败：", "Save failed: ") + saved.error();
                if (longBarWindow != R_INVALID_ID) {
                    Rwindow_request_redraw(longBarWindow);
                }
                return;
            }
            if (!saved->has_value()) {
                return;
            }
            message =
                (isChinese() ? "长截图已保存：" : "Long screenshot saved: ") +
                pathToUtf8(**saved);
        }
        auto notify = request.notify;
        auto finished = std::move(request.onFinished);
        request.onFinished = {};
        stopLongShotWindows();
        longShotActive = false;
        request = {};
        if (notify && !message.empty()) {
            notify(std::move(message), false);
        }
        if (finished) {
            finished();
        }
    }

    void cancelLongShot()
    {
        if (!longShotActive) {
            return;
        }
        auto finished = std::move(request.onFinished);
        request.onFinished = {};
        stopLongShotWindows();
        longShotActive = false;
        request = {};
        if (finished) {
            finished();
        }
    }

    void captureLongShotFrame()
    {
        if (!longShotActive || longDialogOpen || longRegion.width <= 0 ||
            longRegion.height <= 0)
        {
            return;
        }
        if (core::escapeKeyDown()) {
            cancelLongShot();
            return;
        }
        auto frame = core::captureScreenRegion(
            longRegion.x, longRegion.y, longRegion.width, longRegion.height);
        if (!frame) {
            return;
        }
        const core::StitchUpdate update = longStitcher.addFrame(*frame);
        if (update == core::StitchUpdate::Appended) {
            if (!longError.empty()) {
                longError.clear();
            }
            if (longBarWindow != R_INVALID_ID) {
                Rwindow_request_redraw(longBarWindow);
            }
        }
    }

    // ---- painting ----

    void paintDimensionLabel(RPainter *painter, const Rect &rect)
    {
        const int width = static_cast<int>(std::round(rect.right - rect.left));
        const int height = static_cast<int>(std::round(rect.bottom - rect.top));
        const std::string label =
            std::to_string(width) + " × " + std::to_string(height);
        const float labelWidth = std::max(
            64.0f, std::ceil(measureTextWidth(label, kSmallTextSize)) + 16.0f);
        const ViewBounds view = visibleViewBounds();
        float labelY = rect.top - 26.0f;
        if (labelY < view.top + 4.0f) {
            labelY = rect.top + 4.0f;
        }
        labelY = std::clamp(labelY, view.top + 4.0f,
                            std::max(view.top + 4.0f, view.bottom - 26.0f));
        const float labelX =
            std::clamp(rect.left, view.left + 4.0f,
                       std::max(view.left + 4.0f,
                                view.right - labelWidth - 4.0f));
        const Rect labelRect{labelX, labelY, labelX + labelWidth,
                             labelY + 22.0f};
        Rdraw_rect(painter, labelRect.left, labelRect.top,
                   labelRect.right - labelRect.left,
                   labelRect.bottom - labelRect.top, 4.0f, 0.08f, 0.08f, 0.1f,
                   0.88f);
        drawTextCentered(painter, label, labelRect.left, labelRect.top,
                         labelRect.right - labelRect.left,
                         labelRect.bottom - labelRect.top, kSmallTextSize,
                         {1.0f, 1.0f, 1.0f, 1.0f});
    }

    void paintSelectionChrome(RPainter *painter)
    {
        if (!hasSelection) {
            return;
        }
        const Color blue{0.15f, 0.45f, 1.0f, 1.0f};
        Rdraw_rect_outline(painter, selection.left, selection.top,
                           selection.right - selection.left,
                           selection.bottom - selection.top, 0.0f, 2.0f, blue.r,
                           blue.g, blue.b, blue.a);
        for (int i = 0; i < 8; ++i) {
            const Point p = handlePoint(i);
            const Rect handle{p.x - 4.0f, p.y - 4.0f, p.x + 4.0f, p.y + 4.0f};
            Rdraw_rect(painter, handle.left, handle.top,
                       handle.right - handle.left, handle.bottom - handle.top,
                       0.0f, 1.0f, 1.0f, 1.0f, 1.0f);
            Rdraw_rect_outline(painter, handle.left, handle.top,
                               handle.right - handle.left,
                               handle.bottom - handle.top, 0.0f, 1.0f, blue.r,
                               blue.g, blue.b, blue.a);
        }
        paintDimensionLabel(painter, selection);
    }

    void paintToolbar(RPainter *painter)
    {
        if (!hasSelection || buttons.empty()) {
            return;
        }
        Rdraw_rect(painter, toolbarRect.left, toolbarRect.top,
                   toolbarRect.right - toolbarRect.left,
                   toolbarRect.bottom - toolbarRect.top, 8.0f, 0.11f, 0.11f,
                   0.13f, 0.94f);
        for (std::size_t i = 0; i < buttons.size(); ++i) {
            const auto &button = buttons[i];
            const bool hovered = static_cast<int>(i) == hoveredButton ||
                                 button.id == pressedButton;
            if (button.active) {
                Rdraw_rect(painter, button.rect.left, button.rect.top,
                           button.rect.right - button.rect.left,
                           button.rect.bottom - button.rect.top, 5.0f, 0.15f,
                           0.42f, 0.9f, 0.95f);
            }
            else if (hovered) {
                Rdraw_rect(painter, button.rect.left, button.rect.top,
                           button.rect.right - button.rect.left,
                           button.rect.bottom - button.rect.top, 5.0f, 0.3f,
                           0.3f, 0.33f, 0.95f);
            }
            if (button.id == static_cast<int>(ButtonId::Color)) {
                const float centerX = button.rect.left + 13.0f;
                const float centerY =
                    (button.rect.top + button.rect.bottom) * 0.5f;
                Rdraw_circle(painter, centerX, centerY, 6.0f, annotationColor.r,
                             annotationColor.g, annotationColor.b,
                             annotationColor.a);
                constexpr int segments = 24;
                std::vector<Point> circlePoints;
                circlePoints.reserve(segments);
                for (int step = 0; step < segments; ++step) {
                    const float angle = 2.0f * kPi * static_cast<float>(step) /
                                        static_cast<float>(segments);
                    circlePoints.push_back({centerX + std::cos(angle) * 6.0f,
                                            centerY + std::sin(angle) * 6.0f});
                }
                drawClosedPolyline(painter, circlePoints, 1.0f,
                                   {1.0f, 1.0f, 1.0f, 0.85f});
                Rect labelRect = button.rect;
                labelRect.left += 12.0f;
                drawTextCentered(painter, button.label, labelRect.left,
                                 labelRect.top,
                                 labelRect.right - labelRect.left,
                                 labelRect.bottom - labelRect.top, kUiTextSize,
                                 {1.0f, 1.0f, 1.0f, 1.0f});
            }
            else {
                drawTextCentered(painter, button.label, button.rect.left,
                                 button.rect.top,
                                 button.rect.right - button.rect.left,
                                 button.rect.bottom - button.rect.top,
                                 kUiTextSize, {1.0f, 1.0f, 1.0f, 1.0f});
            }
        }
        if (paletteOpen && !palette.empty()) {
            Rdraw_rect(painter, paletteRect.left, paletteRect.top,
                       paletteRect.right - paletteRect.left,
                       paletteRect.bottom - paletteRect.top, 8.0f, 0.11f, 0.11f,
                       0.13f, 0.96f);
            for (const auto &swatch : palette) {
                Rdraw_rect(painter, swatch.rect.left, swatch.rect.top,
                           swatch.rect.right - swatch.rect.left,
                           swatch.rect.bottom - swatch.rect.top, 4.0f,
                           swatch.color.r, swatch.color.g, swatch.color.b,
                           swatch.color.a);
                const bool isSelected =
                    std::abs(swatch.color.r - annotationColor.r) < 0.01f &&
                    std::abs(swatch.color.g - annotationColor.g) < 0.01f &&
                    std::abs(swatch.color.b - annotationColor.b) < 0.01f;
                Rdraw_rect_outline(painter, swatch.rect.left, swatch.rect.top,
                                   swatch.rect.right - swatch.rect.left,
                                   swatch.rect.bottom - swatch.rect.top, 4.0f,
                                   isSelected ? 2.0f : 1.0f, 1.0f, 1.0f, 1.0f,
                                   isSelected ? 1.0f : 0.35f);
            }
        }
        if (shapeMenuOpen && !shapeMenu.empty()) {
            Rdraw_rect(painter, shapeMenuRect.left, shapeMenuRect.top,
                       shapeMenuRect.right - shapeMenuRect.left,
                       shapeMenuRect.bottom - shapeMenuRect.top, 8.0f, 0.11f,
                       0.11f, 0.13f, 0.96f);
            for (std::size_t i = 0; i < shapeMenu.size(); ++i) {
                const auto &item = shapeMenu[i];
                if (item.active) {
                    Rdraw_rect(painter, item.rect.left, item.rect.top,
                               item.rect.right - item.rect.left,
                               item.rect.bottom - item.rect.top, 5.0f, 0.15f,
                               0.42f, 0.9f, 0.95f);
                }
                else if (static_cast<int>(i) == hoveredShapeItem) {
                    Rdraw_rect(painter, item.rect.left, item.rect.top,
                               item.rect.right - item.rect.left,
                               item.rect.bottom - item.rect.top, 5.0f, 0.3f,
                               0.3f, 0.33f, 0.95f);
                }
                drawTextCentered(painter, item.label, item.rect.left,
                                 item.rect.top,
                                 item.rect.right - item.rect.left,
                                 item.rect.bottom - item.rect.top, kUiTextSize,
                                 {1.0f, 1.0f, 1.0f, 1.0f});
            }
        }
        if (recordMenuOpen && !recordMenu.empty()) {
            Rdraw_rect(painter, recordMenuRect.left, recordMenuRect.top,
                       recordMenuRect.right - recordMenuRect.left,
                       recordMenuRect.bottom - recordMenuRect.top, 8.0f, 0.11f,
                       0.11f, 0.13f, 0.96f);
            for (std::size_t i = 0; i < recordMenu.size(); ++i) {
                const auto &item = recordMenu[i];
                if (static_cast<int>(i) == hoveredRecordItem) {
                    Rdraw_rect(painter, item.rect.left, item.rect.top,
                               item.rect.right - item.rect.left,
                               item.rect.bottom - item.rect.top, 5.0f, 0.3f,
                               0.3f, 0.33f, 0.95f);
                }
                drawTextCentered(painter, item.label, item.rect.left,
                                 item.rect.top,
                                 item.rect.right - item.rect.left,
                                 item.rect.bottom - item.rect.top, kUiTextSize,
                                 {1.0f, 1.0f, 1.0f, 1.0f});
            }
        }
        if (!status.empty()) {
            const float width =
                std::ceil(measureTextWidth(status, kUiTextSize)) + 24.0f;
            const ViewBounds view = visibleViewBounds();
            const float x =
                std::clamp(selection.left, view.left + 4.0f,
                           std::max(view.left + 4.0f,
                                    view.right - width - 4.0f));
            float y = selection.top - 34.0f;
            if (y < view.top + 4.0f) {
                y = selection.top + 30.0f;
            }
            y = std::clamp(y, view.top + 4.0f,
                           std::max(view.top + 4.0f, view.bottom - 30.0f));
            const Rect statusRect{x, y, x + width, y + 26.0f};
            if (statusError) {
                Rdraw_rect(painter, statusRect.left, statusRect.top,
                           statusRect.right - statusRect.left,
                           statusRect.bottom - statusRect.top, 5.0f, 0.55f,
                           0.12f, 0.14f, 0.94f);
            }
            else {
                Rdraw_rect(painter, statusRect.left, statusRect.top,
                           statusRect.right - statusRect.left,
                           statusRect.bottom - statusRect.top, 5.0f, 0.12f,
                           0.36f, 0.2f, 0.94f);
            }
            drawTextCentered(painter, status, statusRect.left, statusRect.top,
                             statusRect.right - statusRect.left,
                             statusRect.bottom - statusRect.top, kUiTextSize,
                             {1.0f, 1.0f, 1.0f, 1.0f});
        }
    }

    void paintOcrViews(RPainter *painter)
    {
        if (!ocrActive || ocrViews.empty() || !hasOcrSelection()) {
            return;
        }
        const Color highlight{0.0f, 120.0f / 255.0f, 215.0f / 255.0f, 0.32f};
        for (std::size_t i = 0; i < ocrViews.size(); ++i) {
            std::size_t start = 0;
            std::size_t length = 0;
            if (!ocrSelectionRangeFor(static_cast<int>(i), start, length)) {
                continue;
            }
            const auto &view = ocrViews[i];
            const std::size_t startIndex = boundaryIndex(view, start);
            const std::size_t endIndex = boundaryIndex(view, start + length);
            if (startIndex >= endIndex) {
                continue;
            }
            for (std::size_t index = startIndex; index < endIndex; ++index) {
                const float left =
                    view.box.left + view.prefixWidths[index] * view.scaleX;
                const float right =
                    view.box.left + view.prefixWidths[index + 1] * view.scaleX;
                const float top = view.box.top;
                const float height = view.box.bottom - view.box.top;
                if (right > left) {
                    Rdraw_rect(painter, left, top, right - left, height, 0.0f,
                               highlight.r, highlight.g, highlight.b,
                               highlight.a);
                }
            }
        }
    }

    void paintTextEdit(RPainter *painter)
    {
        if (!editActive || editRect.empty()) {
            return;
        }
        Rdraw_rect_outline(painter, editRect.left, editRect.top,
                           editRect.right - editRect.left,
                           editRect.bottom - editRect.top, 0.0f, 1.0f,
                           editColor.r, editColor.g, editColor.b, 0.95f);
        const std::string composition = currentEditComposition();
        const std::string display = editText + composition;
        const float boxWidth = editRect.right - editRect.left;
        const float displayWidth = measureTextWidth(display, 20.0f);
        const float scroll =
            std::max(0.0f, displayWidth - std::max(0.0f, boxWidth - 10.0f));
        const float textX = editX - scroll;
        Rdraw_push_clip_rect(
            painter, editRect.left + 2.0f, editRect.top + 2.0f,
            std::max(0.0f, boxWidth - 4.0f),
            std::max(0.0f, editRect.bottom - editRect.top - 4.0f));
        if (!display.empty()) {
            Rdraw_text(painter, R_INVALID_ID, 20.0f, textX, editY,
                       display.c_str(), editColor.r, editColor.g, editColor.b,
                       editColor.a);
            if (!composition.empty()) {
                const float textWidth = measureTextWidth(editText, 20.0f);
                Rdraw_line(painter, textX + textWidth, editY + 23.0f,
                           textX + displayWidth, editY + 23.0f, 1.0f,
                           editColor.r, editColor.g, editColor.b, editColor.a);
            }
        }
        if (caretVisible) {
            const float caretX = textX + displayWidth;
            Rdraw_line(painter, caretX, editY + 2.0f, caretX, editY + 22.0f,
                       1.5f, editColor.r, editColor.g, editColor.b,
                       editColor.a);
        }
        Rdraw_pop_clip_rect(painter);
    }

    void paint(RPainter *painter, float width, float height)
    {
        (void)width;
        (void)height;
        layoutToolbar();
        const float screenWidth = static_cast<float>(desktopWidth);
        const float screenHeight = static_cast<float>(desktopHeight);
        if (snapshotTexture != R_INVALID_ID) {
            Rdraw_image(painter, snapshotTexture, 0.0f, 0.0f, screenWidth,
                        screenHeight, 1.0f, 1.0f, 1.0f, 1.0f);
        }
        const Color mask{0.0f, 0.0f, 0.0f, 0.45f};
        if (!hasSelection) {
            if (snapHoverRect && !snapHoverRect->empty()) {
                const Rect &hover = *snapHoverRect;
                Rdraw_rect(painter, 0.0f, 0.0f, screenWidth, hover.top, 0.0f,
                           mask.r, mask.g, mask.b, mask.a);
                Rdraw_rect(painter, 0.0f, hover.bottom, screenWidth,
                           screenHeight - hover.bottom, 0.0f, mask.r, mask.g,
                           mask.b, mask.a);
                Rdraw_rect(painter, 0.0f, hover.top, hover.left,
                           hover.bottom - hover.top, 0.0f, mask.r, mask.g,
                           mask.b, mask.a);
                Rdraw_rect(painter, hover.right, hover.top,
                           screenWidth - hover.right, hover.bottom - hover.top,
                           0.0f, mask.r, mask.g, mask.b, mask.a);
                const Color blue{0.15f, 0.45f, 1.0f, 1.0f};
                Rdraw_rect_outline(painter, hover.left, hover.top,
                                   hover.right - hover.left,
                                   hover.bottom - hover.top, 0.0f, 2.0f, blue.r,
                                   blue.g, blue.b, blue.a);
                paintDimensionLabel(painter, hover);
            }
            else {
                Rdraw_rect(painter, 0.0f, 0.0f, screenWidth, screenHeight, 0.0f,
                           mask.r, mask.g, mask.b, mask.a);
            }
        }
        else {
            Rdraw_rect(painter, 0.0f, 0.0f, screenWidth, selection.top, 0.0f,
                       mask.r, mask.g, mask.b, mask.a);
            Rdraw_rect(painter, 0.0f, selection.bottom, screenWidth,
                       screenHeight - selection.bottom, 0.0f, mask.r, mask.g,
                       mask.b, mask.a);
            Rdraw_rect(painter, 0.0f, selection.top, selection.left,
                       selection.bottom - selection.top, 0.0f, mask.r, mask.g,
                       mask.b, mask.a);
            Rdraw_rect(painter, selection.right, selection.top,
                       screenWidth - selection.right,
                       selection.bottom - selection.top, 0.0f, mask.r, mask.g,
                       mask.b, mask.a);
            Rdraw_push_clip_rect(painter, selection.left, selection.top,
                                 selection.right - selection.left,
                                 selection.bottom - selection.top);
            for (const auto &annotation : annotations) {
                drawAnnotation(painter, annotation, 0.0f, 0.0f);
            }
            if (selectedAnnotation >= 0 &&
                selectedAnnotation < static_cast<int>(annotations.size()))
            {
                const Rect bounds = annotationBounds(
                    annotations[static_cast<std::size_t>(selectedAnnotation)]);
                const Color handleColor{0.35f, 0.75f, 1.0f, 0.95f};
                Rdraw_rect_outline(painter, bounds.left, bounds.top,
                                   bounds.right - bounds.left,
                                   bounds.bottom - bounds.top, 0.0f, 1.5f,
                                   handleColor.r, handleColor.g, handleColor.b,
                                   handleColor.a);
                for (int i = 0; i < 8; ++i) {
                    const Point point = annotationHandlePoint(bounds, i);
                    const Rect handle{point.x - 4.0f, point.y - 4.0f,
                                      point.x + 4.0f, point.y + 4.0f};
                    Rdraw_rect(painter, handle.left, handle.top,
                               handle.right - handle.left,
                               handle.bottom - handle.top, 0.0f, 1.0f, 1.0f,
                               1.0f, 1.0f);
                    Rdraw_rect_outline(painter, handle.left, handle.top,
                                       handle.right - handle.left,
                                       handle.bottom - handle.top, 0.0f, 1.0f,
                                       handleColor.r, handleColor.g,
                                       handleColor.b, handleColor.a);
                }
            }
            if (dragMode == DragMode::Annotate) {
                Annotation preview;
                preview.kind = shapeKind;
                preview.x1 = dragStart.x;
                preview.y1 = dragStart.y;
                preview.x2 = dragCurrent.x;
                preview.y2 = dragCurrent.y;
                preview.color = annotationColor;
                drawAnnotation(painter, preview, 0.0f, 0.0f);
            }
            paintOcrViews(painter);
            paintTextEdit(painter);
            Rdraw_pop_clip_rect(painter);
        }

        paintSelectionChrome(painter);

        if (!hasSelection) {
            if (!snapHoverRect || snapHoverRect->empty()) {
                const std::string hint = tr(
                    "移动鼠标自动吸附 · Tab 切换窗口/元素 · 滚轮切换层级 · "
                    "拖动框选 · Esc 取消",
                    "Hover to snap · Tab switch window/element · Wheel change "
                    "level · Drag to select · Esc cancel");
                const float width =
                    std::ceil(measureTextWidth(hint, kUiTextSize)) + 36.0f;
                const float x = (screenWidth - width) * 0.5f;
                const float y = screenHeight * 0.5f - 22.0f;
                const Rect hintRect{x, y, x + width, y + 44.0f};
                Rdraw_rect(painter, hintRect.left, hintRect.top,
                           hintRect.right - hintRect.left,
                           hintRect.bottom - hintRect.top, 10.0f, 0.08f, 0.08f,
                           0.1f, 0.9f);
                drawTextCentered(painter, hint, hintRect.left, hintRect.top,
                                 hintRect.right - hintRect.left,
                                 hintRect.bottom - hintRect.top, kUiTextSize,
                                 {1.0f, 1.0f, 1.0f, 1.0f});
            }
        }
        else {
            if (ocrBusy) {
                const std::string busy =
                    tr("正在识别文字...", "Running OCR...");
                const float width =
                    std::ceil(measureTextWidth(busy, kUiTextSize)) + 28.0f;
                const ViewBounds view = visibleViewBounds();
                const float x =
                    std::clamp(selection.left, view.left + 4.0f,
                               std::max(view.left + 4.0f,
                                        view.right - width - 4.0f));
                float y = selection.top - 34.0f;
                if (y < view.top + 4.0f) {
                    y = selection.top + 30.0f;
                }
                y = std::clamp(y, view.top + 4.0f,
                               std::max(view.top + 4.0f, view.bottom - 30.0f));
                const Rect busyRect{x, y, x + width, y + 26.0f};
                Rdraw_rect(painter, busyRect.left, busyRect.top,
                           busyRect.right - busyRect.left,
                           busyRect.bottom - busyRect.top, 5.0f, 0.1f, 0.35f,
                           0.82f, 0.94f);
                drawTextCentered(painter, busy, busyRect.left, busyRect.top,
                                 busyRect.right - busyRect.left,
                                 busyRect.bottom - busyRect.top, kUiTextSize,
                                 {1.0f, 1.0f, 1.0f, 1.0f});
            }
            paintToolbar(painter);
        }
    }

    // ---- input ----

    void setCursor(RCursor cursor)
    {
        if (widget != R_INVALID_ID) {
            Rwidget_set_cursor(widget, cursor);
        }
    }

    void setHandleCursor(int handle)
    {
        if (handle == 0 || handle == 4) {
            setCursor(R_CURSOR_RESIZE_NWSE);
        }
        else if (handle == 2 || handle == 6) {
            setCursor(R_CURSOR_RESIZE_NESW);
        }
        else if (handle == 1 || handle == 5) {
            setCursor(R_CURSOR_RESIZE_V);
        }
        else if (handle == 3 || handle == 7) {
            setCursor(R_CURSOR_RESIZE_H);
        }
        else {
            setCursor(R_CURSOR_MOVE);
        }
    }

    void updateCursor(float x, float y)
    {
        if (editActive) {
            setCursor(R_CURSOR_IBEAM);
            return;
        }
        if (pressedButton >= 0 || hitButton(x, y) >= 0 ||
            (paletteOpen && pointInPalette(x, y)) ||
            (shapeMenuOpen && pointInShapeMenu(x, y)) ||
            (recordMenuOpen && pointInRecordMenu(x, y)))
        {
            setCursor(R_CURSOR_ARROW);
            return;
        }
        if (!hasSelection) {
            setCursor(R_CURSOR_CROSSHAIR);
            return;
        }
        if (ocrActive) {
            setCursor(ocrRegionAt(x, y) >= 0 ? R_CURSOR_IBEAM : R_CURSOR_ARROW);
            return;
        }
        if (tool == ButtonId::Text && pointInSelection(x, y) &&
            (selectedAnnotation < 0 ||
             selectedAnnotation >= static_cast<int>(annotations.size()) ||
             annotationHandleAt(
                 annotationBounds(
                     annotations[static_cast<std::size_t>(selectedAnnotation)]),
                 x, y) < 0))
        {
            setCursor(R_CURSOR_IBEAM);
            return;
        }
        if (tool == ButtonId::Select) {
            const int handle = hitHandle(x, y);
            if (handle >= 0) {
                setHandleCursor(handle);
                return;
            }
        }
        if (selectedAnnotation >= 0 &&
            selectedAnnotation < static_cast<int>(annotations.size()))
        {
            const int annotationHandle = annotationHandleAt(
                annotationBounds(
                    annotations[static_cast<std::size_t>(selectedAnnotation)]),
                x, y);
            if (annotationHandle >= 0) {
                setHandleCursor(annotationHandle);
                return;
            }
        }
        if (tool == ButtonId::Select) {
            if (hitAnnotation(x, y) >= 0) {
                setCursor(R_CURSOR_MOVE);
                return;
            }
            if (pointInSelection(x, y)) {
                setCursor(R_CURSOR_MOVE);
                return;
            }
        }
        setCursor(R_CURSOR_CROSSHAIR);
    }

    void onMouseDown(float x, float y)
    {
        if (editActive) {
            commitTextEdit();
            return;
        }
        if (!hasSelection) {
            refreshSnapCandidates(x, y);
        }
        layoutToolbar();
        if (recordMenuOpen) {
            const int item = hitRecordMenu(x, y);
            if (item >= 0) {
                startRecordingFormat(
                    recordMenu[static_cast<std::size_t>(item)].format);
                return;
            }
            if (pointInRecordMenu(x, y)) {
                return;
            }
            if (hitButton(x, y) != static_cast<int>(ButtonId::Record)) {
                recordMenuOpen = false;
            }
        }
        if (shapeMenuOpen) {
            const int item = hitShapeMenu(x, y);
            if (item >= 0) {
                selectShapeKind(shapeMenu[static_cast<std::size_t>(item)].kind);
                return;
            }
            if (pointInShapeMenu(x, y)) {
                return;
            }
            if (hitButton(x, y) != static_cast<int>(ButtonId::Shape)) {
                shapeMenuOpen = false;
            }
        }
        if (paletteOpen) {
            const int swatch = hitPalette(x, y);
            if (swatch >= 0) {
                pickPaletteColor(swatch);
                return;
            }
            if (pointInPalette(x, y)) {
                return;
            }
            if (hitButton(x, y) != static_cast<int>(ButtonId::Color)) {
                paletteOpen = false;
            }
        }
        const int button = hitButton(x, y);
        if (button >= 0) {
            pressedButton = button;
            invalidate();
            return;
        }
        if (!buttons.empty() && x >= toolbarRect.left &&
            x <= toolbarRect.right && y >= toolbarRect.top &&
            y <= toolbarRect.bottom)
        {
            return;
        }
        dragStart = {x, y};
        dragCurrent = dragStart;

        if (ocrActive) {
            const int region = ocrRegionAt(x, y);
            if (region >= 0) {
                std::size_t position = 0;
                mapOcrPointToPosition(
                    ocrViews[static_cast<std::size_t>(region)], x, y, position);
                ocrAnchorRegion = region;
                ocrAnchorPos = position;
                ocrFocusRegion = region;
                ocrFocusPos = position;
                dragMode = DragMode::OcrSelect;
                clearStatus();
            }
            else {
                clearOcrSelection();
                clearStatus();
                dragMode = DragMode::None;
            }
            invalidate();
            return;
        }
        if (!hasSelection) {
            clearSelectionContent();
            tool = ButtonId::Select;
            dragMode = DragMode::NewSelection;
            autoClickCandidate =
                snapHoverRect.has_value() && !snapHoverRect->empty();
            invalidate();
            return;
        }
        if (tool == ButtonId::Select && !pointInSelection(x, y) &&
            hitHandle(x, y) < 0)
        {
            hasSelection = false;
            selection = {};
            clearSelectionContent();
            dragMode = DragMode::NewSelection;
            autoClickCandidate = false;
            invalidate();
            return;
        }
        if (tool != ButtonId::Select && selectedAnnotation >= 0 &&
            selectedAnnotation < static_cast<int>(annotations.size()))
        {
            const int annotationHandle = annotationHandleAt(
                annotationBounds(
                    annotations[static_cast<std::size_t>(selectedAnnotation)]),
                x, y);
            if (annotationHandle >= 0) {
                clearOcrViewsOnly();
                resizeAnnotationHandle = annotationHandle;
                dragAnnotation =
                    annotations[static_cast<std::size_t>(selectedAnnotation)];
                dragAnnotationBounds = annotationBounds(dragAnnotation);
                dragStart = {x, y};
                dragMode = DragMode::ResizeAnnotation;
                invalidate();
                return;
            }
        }
        switch (tool) {
        case ButtonId::Select: {
            const int handle = hitHandle(x, y);
            int annotationHandle = -1;
            if (handle < 0 && selectedAnnotation >= 0 &&
                selectedAnnotation < static_cast<int>(annotations.size()))
            {
                annotationHandle = annotationHandleAt(
                    annotationBounds(annotations[static_cast<std::size_t>(
                        selectedAnnotation)]),
                    x, y);
            }
            const int annotation =
                handle < 0 && annotationHandle < 0 ? hitAnnotation(x, y) : -1;
            if (handle >= 0) {
                clearOcrViewsOnly();
                resizeHandle = handle;
                dragStartSelection = selection;
                dragMode = DragMode::ResizeSelection;
            }
            else if (annotationHandle >= 0) {
                clearOcrViewsOnly();
                resizeAnnotationHandle = annotationHandle;
                dragAnnotation =
                    annotations[static_cast<std::size_t>(selectedAnnotation)];
                dragAnnotationBounds = annotationBounds(dragAnnotation);
                dragStart = {x, y};
                dragMode = DragMode::ResizeAnnotation;
            }
            else if (annotation >= 0) {
                clearOcrViewsOnly();
                selectedAnnotation = annotation;
                movingAnnotation = annotation;
                dragAnnotation =
                    annotations[static_cast<std::size_t>(annotation)];
                dragStart = {x, y};
                dragMode = DragMode::MoveAnnotation;
            }
            else if (pointInSelection(x, y)) {
                clearOcrViewsOnly();
                selectedAnnotation = -1;
                dragStartSelection = selection;
                dragStart = {x, y};
                dragMode = DragMode::MoveSelection;
            }
            else {
                clearSelectionContent();
                hasSelection = false;
                selection = {};
                dragMode = DragMode::NewSelection;
            }
            break;
        }
        case ButtonId::Shape:
            if (pointInSelection(x, y)) {
                selectedAnnotation = -1;
                dragStart = {x, y};
                dragCurrent = dragStart;
                dragMode = DragMode::Annotate;
            }
            break;
        case ButtonId::Text:
            openTextEdit(x, y);
            return;
        default:
            break;
        }
        invalidate();
    }

    void onMouseMove(float x, float y)
    {
        layoutToolbar();
        if (!buttons.empty()) {
            const int hovered = hitButton(x, y);
            if (hovered != hoveredButton) {
                hoveredButton = hovered;
                invalidate();
            }
        }
        if (shapeMenuOpen) {
            const int hoveredItem = hitShapeMenu(x, y);
            if (hoveredItem != hoveredShapeItem) {
                hoveredShapeItem = hoveredItem;
                invalidate();
            }
        }
        if (recordMenuOpen) {
            const int hoveredItem = hitRecordMenu(x, y);
            if (hoveredItem != hoveredRecordItem) {
                hoveredRecordItem = hoveredItem;
                invalidate();
            }
        }
        if (dragMode == DragMode::None) {
            if (!hasSelection && !editActive) {
                refreshSnapCandidates(x, y);
                invalidate();
            }
            updateCursor(x, y);
            return;
        }
        dragCurrent = {x, y};
        switch (dragMode) {
        case DragMode::NewSelection:
            if (autoClickCandidate) {
                if (std::hypot(x - dragStart.x, y - dragStart.y) < 4.0f) {
                    break;
                }
                autoClickCandidate = false;
            }
            setSelection(dragStart.x, dragStart.y, x, y);
            break;
        case DragMode::MoveSelection: {
            const float dx = x - dragStart.x;
            const float dy = y - dragStart.y;
            const float width =
                dragStartSelection.right - dragStartSelection.left;
            const float height =
                dragStartSelection.bottom - dragStartSelection.top;
            const float left = std::clamp(
                dragStartSelection.left + dx, 0.0f,
                std::max(0.0f, static_cast<float>(desktopWidth) - width));
            const float top = std::clamp(
                dragStartSelection.top + dy, 0.0f,
                std::max(0.0f, static_cast<float>(desktopHeight) - height));
            selection = Rect{left, top, left + width, top + height};
            break;
        }
        case DragMode::ResizeSelection: {
            Rect rect = dragStartSelection;
            const int h = resizeHandle;
            const float cx =
                std::clamp(x, 0.0f, static_cast<float>(desktopWidth));
            const float cy =
                std::clamp(y, 0.0f, static_cast<float>(desktopHeight));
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
            selection = clampRect(rect, static_cast<float>(desktopWidth),
                                  static_cast<float>(desktopHeight));
            break;
        }
        case DragMode::Annotate: {
            const float cx = std::clamp(x, selection.left, selection.right);
            const float cy = std::clamp(y, selection.top, selection.bottom);
            dragCurrent = {cx, cy};
            break;
        }
        case DragMode::MoveAnnotation: {
            if (movingAnnotation >= 0 &&
                movingAnnotation < static_cast<int>(annotations.size()))
            {
                const float dx = x - dragStart.x;
                const float dy = y - dragStart.y;
                const Rect bounds = annotationBounds(dragAnnotation);
                float finalDx = dx;
                float finalDy = dy;
                const float minDx = selection.left - bounds.left;
                const float maxDx = selection.right - bounds.right;
                if (minDx <= maxDx) {
                    finalDx = std::clamp(dx, minDx, maxDx);
                }
                const float minDy = selection.top - bounds.top;
                const float maxDy = selection.bottom - bounds.bottom;
                if (minDy <= maxDy) {
                    finalDy = std::clamp(dy, minDy, maxDy);
                }
                Annotation moved = dragAnnotation;
                moved.x1 += finalDx;
                moved.y1 += finalDy;
                moved.x2 += finalDx;
                moved.y2 += finalDy;
                annotations[static_cast<std::size_t>(movingAnnotation)] =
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
                ocrFocusRegion = hit.region;
                ocrFocusPos = hit.position;
            }
            break;
        }
        case DragMode::None:
            break;
        }
        updateCursor(x, y);
        invalidate();
    }

    void onMouseUp(float x, float y)
    {
        if (pressedButton >= 0) {
            const int pressed = pressedButton;
            pressedButton = -1;
            if (hitButton(x, y) == pressed) {
                executeButton(pressed);
            }
            invalidate();
            return;
        }
        if (dragMode == DragMode::None) {
            return;
        }
        const DragMode mode = dragMode;
        dragMode = DragMode::None;
        switch (mode) {
        case DragMode::NewSelection:
            if (autoClickCandidate) {
                autoClickCandidate = false;
                if (snapHoverRect && !snapHoverRect->empty()) {
                    selection = *snapHoverRect;
                    hasSelection = (selection.right - selection.left >= 3.0f &&
                                    selection.bottom - selection.top >= 3.0f);
                    if (hasSelection) {
                        tool = ButtonId::Select;
                        hoverCandidates.clear();
                        snapHoverRect.reset();
                    }
                }
                if (!hasSelection) {
                    clearSelectionContent();
                    refreshSnapCandidates(x, y);
                }
                break;
            }
            setSelection(dragStart.x, dragStart.y, x, y);
            if (!hasSelection) {
                clearSelectionContent();
            }
            else {
                tool = ButtonId::Select;
                hoverCandidates.clear();
                snapHoverRect.reset();
            }
            break;
        case DragMode::MoveSelection:
        case DragMode::ResizeSelection:
            break;
        case DragMode::Annotate: {
            const float x1 = dragStart.x;
            const float y1 = dragStart.y;
            const float x2 = dragCurrent.x;
            const float y2 = dragCurrent.y;
            const bool lineLike = isLineLike(shapeKind);
            const bool largeEnough =
                lineLike
                    ? (std::hypot(x2 - x1, y2 - y1) >= 4.0f)
                    : (std::abs(x2 - x1) >= 3.0f && std::abs(y2 - y1) >= 3.0f);
            if (largeEnough) {
                Annotation annotation;
                annotation.kind = shapeKind;
                annotation.x1 = x1;
                annotation.y1 = y1;
                annotation.x2 = x2;
                annotation.y2 = y2;
                annotation.color = annotationColor;
                annotations.push_back(std::move(annotation));
                selectedAnnotation = static_cast<int>(annotations.size()) - 1;
            }
            break;
        }
        case DragMode::MoveAnnotation:
            movingAnnotation = -1;
            break;
        case DragMode::ResizeAnnotation:
            resizeAnnotationHandle = -1;
            break;
        case DragMode::OcrSelect:
        case DragMode::None:
            break;
        }
        updateCursor(x, y);
        invalidate();
    }

    bool onKeyDown(RKey key, Ruint modifiers)
    {
        const bool ctrl = (modifiers & R_MOD_CTRL) != 0;
        if (editActive) {
            if (key == R_KEY_ESCAPE) {
                cancelTextEdit();
                return true;
            }
            if (key == R_KEY_ENTER || key == R_KEY_KP_ENTER) {
                commitTextEdit();
                return true;
            }
            if (key == R_KEY_BACKSPACE) {
                if (!editText.empty()) {
                    editText.erase(prevUtf8(editText, editText.size()));
                }
                caretVisible = true;
                invalidate();
                return true;
            }
            if (ctrl && key == R_KEY_V) {
                const char *clipboard = Rclipboard_get_text();
                if (clipboard && clipboard[0]) {
                    std::string pasted(clipboard);
                    for (char &ch : pasted) {
                        if (ch == '\r' || ch == '\n') {
                            ch = ' ';
                        }
                    }
                    editText += pasted;
                }
                caretVisible = true;
                invalidate();
                return true;
            }
            return true;
        }
        if (key == R_KEY_TAB && !hasSelection) {
            if (toggleSnapMode()) {
                return true;
            }
        }
        if (key == R_KEY_ESCAPE) {
            if (recordMenuOpen) {
                recordMenuOpen = false;
                invalidate();
                return true;
            }
            if (shapeMenuOpen) {
                shapeMenuOpen = false;
                invalidate();
                return true;
            }
            if (paletteOpen) {
                paletteOpen = false;
                invalidate();
                return true;
            }
            hideOverlay();
            return true;
        }
        if (key == R_KEY_DELETE || key == R_KEY_BACKSPACE) {
            deleteSelectedAnnotation();
            return true;
        }
        if (ctrl && key == R_KEY_A && ocrActive) {
            selectAllOcr();
            return true;
        }
        if (key == R_KEY_ENTER || key == R_KEY_KP_ENTER) {
            if (ocrActive && !selectedOcrText().empty()) {
                copyOcrText(true);
            }
            else if (hasSelection) {
                copySelection();
            }
            return true;
        }
        if (ctrl && key == R_KEY_Z) {
            if (!annotations.empty()) {
                annotations.pop_back();
                if (selectedAnnotation >= static_cast<int>(annotations.size()))
                {
                    selectedAnnotation =
                        static_cast<int>(annotations.size()) - 1;
                }
                clearOcrViewsOnly();
                invalidate();
            }
            return true;
        }
        if (ctrl && key == R_KEY_C) {
            if (ocrActive) {
                copyOcrText(false);
            }
            else if (hasSelection) {
                copySelection();
            }
            return true;
        }
        return false;
    }

    int handleEvent(const REvent *event)
    {
        switch (event->type) {
        case R_EVENT_MOUSE_DOWN:
            if (widget != R_INVALID_ID) {
                Rwidget_focus(widget);
            }
            if (event->button == R_MOUSE_LEFT) {
                if (event->clicks >= 2 && ocrActive) {
                    const int region = ocrRegionAt(event->x, event->y);
                    if (region >= 0) {
                        selectOcrLine(region);
                    }
                    else {
                        clearOcrSelection();
                        clearStatus();
                        invalidate();
                    }
                    dragMode = DragMode::None;
                    return R_TRUE;
                }
                onMouseDown(event->x, event->y);
                return R_TRUE;
            }
            if (event->button == R_MOUSE_RIGHT) {
                if (editActive) {
                    cancelTextEdit();
                }
                else {
                    hideOverlay();
                }
                return R_TRUE;
            }
            return R_TRUE;
        case R_EVENT_MOUSE_MOVE:
            onMouseMove(event->x, event->y);
            return R_TRUE;
        case R_EVENT_MOUSE_UP:
            if (event->button == R_MOUSE_LEFT) {
                onMouseUp(event->x, event->y);
            }
            return R_TRUE;
        case R_EVENT_KEY_DOWN:
            return onKeyDown(event->key, event->modifiers) ? R_TRUE : R_FALSE;
        case R_EVENT_TEXT:
            if (editActive) {
                appendUtf8(editText, event->codepoint);
                caretVisible = true;
                invalidate();
                return R_TRUE;
            }
            return R_FALSE;
        case R_EVENT_MOUSE_WHEEL: {
            if (!hasSelection && !editActive && dragMode == DragMode::None) {
                const float delta =
                    event->wheel_y != 0.0f ? event->wheel_y : event->wheel_x;
                if (delta > 0.0001f) {
                    cycleSnapLevel(1);
                }
                else if (delta < -0.0001f) {
                    cycleSnapLevel(-1);
                }
            }
            return R_TRUE;
        }
        default:
            break;
        }
        return R_FALSE;
    }

    // Thread-shared command state.
    std::mutex mutex;
    std::optional<core::ScreenshotRequest> pendingRequest;
    bool pendingCancel = false;

    // UI-thread state.
    bool showing = false;
    core::ScreenshotRequest request;
    int desktopWidth = 0;
    int desktopHeight = 0;
    Rid window = R_INVALID_ID;
    Rid widget = R_INVALID_ID;
    Rid snapshotTexture = R_INVALID_ID;
    std::vector<Rid> retiredWindows;
    std::vector<Rid> retiredTextures;

    bool hasSelection = false;
    Rect selection;
    Rect dragStartSelection;
    Point dragStart;
    Point dragCurrent;
    DragMode dragMode = DragMode::None;
    int resizeHandle = -1;
    ButtonId tool = ButtonId::Select;
    std::vector<Annotation> annotations;
    int selectedAnnotation = -1;
    int movingAnnotation = -1;
    int resizeAnnotationHandle = -1;
    Rect dragAnnotationBounds;
    Annotation dragAnnotation;
    Color annotationColor = {1.0f, 0.23f, 0.19f, 1.0f};
    bool paletteOpen = false;
    std::vector<PaletteSwatch> palette;
    Rect paletteRect;
    Annotation::Kind shapeKind = Annotation::Kind::Rectangle;
    bool shapeMenuOpen = false;
    std::vector<ShapeMenuItem> shapeMenu;
    Rect shapeMenuRect;
    int hoveredShapeItem = -1;
    bool recordMenuOpen = false;
    std::vector<RecordMenuItem> recordMenu;
    Rect recordMenuRect;
    int hoveredRecordItem = -1;
    std::vector<ToolButton> buttons;
    Rect toolbarRect;
    int hoveredButton = -1;
    int pressedButton = -1;
    std::string status;
    bool statusError = false;
    Rid statusTimer = R_INVALID_ID;

    bool editActive = false;
    std::string editText;
    float editX = 0.0f;
    float editY = 0.0f;
    Rect editRect;
    Color editColor = {1.0f, 0.23f, 0.19f, 1.0f};
    bool caretVisible = true;
    Rid caretTimer = R_INVALID_ID;

    std::vector<core::SnapWindow> snapWindows;
    std::vector<Rect> hoverCandidates;
    std::optional<Rect> snapHoverRect;
    int snapLevel = 0;
    bool snapWindowOnly = false;
    bool snapHasMouse = false;
    float lastSnapMouseX = 0.0f;
    float lastSnapMouseY = 0.0f;
    int snapEpoch = 0;
    std::uintptr_t snapWindowHandle = 0;
    std::shared_ptr<std::atomic_bool> snapCancelToken;
    bool autoClickCandidate = false;

    bool longShotActive = false;
    bool longDialogOpen = false;
    core::ScrollStitcher longStitcher;
    core::ScreenRect longRegion;
    Rid longBorderWindow = R_INVALID_ID;
    Rid longBorderWidget = R_INVALID_ID;
    Rid longBarWindow = R_INVALID_ID;
    Rid longBarWidget = R_INVALID_ID;
    Rid longTimer = R_INVALID_ID;
    float longScale = 1.0f;
    bool longHoverCopy = false;
    bool longHoverSave = false;
    bool longHoverCancel = false;
    std::string longError;

    bool ocrActive = false;
    bool ocrBusy = false;
    int ocrEpoch = 0;
    std::mutex ocrMutex;
    std::optional<OcrOutcome> ocrOutcome;
    std::vector<OcrRegionView> ocrViews;
    std::string ocrResultText;
    int ocrAnchorRegion = -1;
    std::size_t ocrAnchorPos = 0;
    int ocrFocusRegion = -1;
    std::size_t ocrFocusPos = 0;
};

RavenScreenshotOverlay::RavenScreenshotOverlay()
    : m_state(std::make_shared<ScreenshotState>())
{
}

RavenScreenshotOverlay::~RavenScreenshotOverlay()
{
    m_state->requestCancel();
}

void RavenScreenshotOverlay::show(core::ScreenshotRequest request)
{
    m_state->requestShow(std::move(request));
}

void RavenScreenshotOverlay::cancel()
{
    m_state->requestCancel();
}
} // namespace

std::unique_ptr<core::ScreenshotOverlay> createRavenScreenshotOverlay()
{
    return std::make_unique<RavenScreenshotOverlay>();
}
} // namespace zenny::gui
