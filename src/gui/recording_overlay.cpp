#include "raven_overlays.h"

#include "../core/recording_options.h"
#include "../core/recording_overlay.h"
#include "../core/screenshot.h"

#include <Raven.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace zenny::gui
{
namespace
{
void measureText(const std::string &text, float size, float &width,
                 float &height)
{
    width = 0.0f;
    height = 0.0f;
    Rfont_measure_text(R_INVALID_ID, size, text.c_str(), &width, &height);
}

void drawTextCentered(RPainter *painter, const std::string &text, float x,
                      float y, float width, float height, float size, float r,
                      float g, float b, float a)
{
    float textWidth = 0.0f;
    float textHeight = 0.0f;
    measureText(text, size, textWidth, textHeight);
    Rdraw_text(painter, R_INVALID_ID, size, x + (width - textWidth) * 0.5f,
               y + (height - textHeight) * 0.5f, text.c_str(), r, g, b, a);
}

void drawTextLeft(RPainter *painter, const std::string &text, float x, float y,
                  float height, float size, float r, float g, float b, float a)
{
    float textWidth = 0.0f;
    float textHeight = 0.0f;
    measureText(text, size, textWidth, textHeight);
    Rdraw_text(painter, R_INVALID_ID, size, x, y + (height - textHeight) * 0.5f,
               text.c_str(), r, g, b, a);
}

struct Rect
{
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;
};

bool rectContains(const Rect &rect, float x, float y)
{
    return x >= rect.left && x <= rect.right && y >= rect.top &&
           y <= rect.bottom;
}

struct PendingShow
{
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool chinese = true;
    core::RecordingFormat format = core::RecordingFormat::Mp4;
    core::ScreenRecordingOptions options;
    core::RecordingOverlayCallbacks callbacks;
};

class RavenRecordingOverlay;

class SharedState final : public std::enable_shared_from_this<SharedState>
{
public:
    void requestShow(int x, int y, int width, int height, bool chinese,
                     core::RecordingFormat format,
                     const core::ScreenRecordingOptions &options,
                     core::RecordingOverlayCallbacks callbacks)
    {
        {
            std::lock_guard lock(mutex);
            pendingShow =
                PendingShow{x,       y,      width,   height,
                            chinese, format, options, std::move(callbacks)};
            pendingState.reset();
            pendingHide = false;
        }
        postCommand();
    }

    void requestState(core::RecordingOverlayState newState)
    {
        {
            std::lock_guard lock(mutex);
            pendingState = newState;
        }
        postCommand();
    }

    void requestHide()
    {
        {
            std::lock_guard lock(mutex);
            pendingShow.reset();
            pendingState.reset();
            pendingHide = true;
        }
        postCommand();
    }

private:
    friend class RavenRecordingOverlay;

    enum class ButtonId
    {
        None = -1,
        Primary = 0,
        Secondary = 1,
        Quality = 2,
        Codec = 3,
        Audio = 4,
        Mouse = 5,
        Keyboard = 6,
    };

    struct Layout
    {
        Rect primary;
        Rect secondary;
        Rect quality;
        Rect codec;
        Rect audio;
        Rect mouse;
        Rect keyboard;
    };

    static void taskEntry(void *data)
    {
        std::unique_ptr<std::shared_ptr<SharedState>> holder(
            static_cast<std::shared_ptr<SharedState> *>(data));
        if (holder && *holder) {
            (*holder)->drain();
        }
    }

    void postCommand()
    {
        auto *holder = new std::shared_ptr<SharedState>(shared_from_this());
        Rtask_post(&SharedState::taskEntry, holder);
    }

    void drain()
    {
        std::optional<PendingShow> show;
        std::optional<core::RecordingOverlayState> state;
        bool hide = false;
        {
            std::lock_guard lock(mutex);
            if (pendingHide) {
                hide = true;
                pendingHide = false;
                pendingShow.reset();
                pendingState.reset();
            }
            else {
                if (pendingShow) {
                    show = std::move(*pendingShow);
                    pendingShow.reset();
                }
                if (pendingState) {
                    state = pendingState;
                    pendingState.reset();
                }
            }
        }
        if (hide) {
            doHide();
            return;
        }
        if (show) {
            doShow(std::move(*show));
        }
        if (state) {
            applyState(*state);
            if (barWindow != R_INVALID_ID) {
                Rwindow_request_redraw(barWindow);
            }
        }
    }

    float scaled(float value) const
    {
        return value * scale;
    }

    Layout layout() const
    {
        Layout result;
        const float row1Top = scaled(8.0f);
        const float row2Top = scaled(42.0f);
        const float buttonHeight = scaled(28.0f);
        result.primary = Rect{scaled(92.0f), row1Top, scaled(170.0f),
                              row1Top + buttonHeight};
        result.secondary = Rect{scaled(176.0f), row1Top, scaled(244.0f),
                                row1Top + buttonHeight};
        result.quality = Rect{scaled(252.0f), row1Top, scaled(362.0f),
                              row1Top + buttonHeight};
        result.codec = Rect{scaled(368.0f), row1Top, scaled(452.0f),
                            row1Top + buttonHeight};
        result.audio = Rect{scaled(10.0f), row2Top, scaled(152.0f),
                            row2Top + buttonHeight};
        result.mouse = Rect{scaled(160.0f), row2Top, scaled(270.0f),
                            row2Top + buttonHeight};
        result.keyboard = Rect{scaled(278.0f), row2Top, scaled(388.0f),
                               row2Top + buttonHeight};
        return result;
    }

    bool supportsAudio() const
    {
        return format != core::RecordingFormat::Gif;
    }

    bool isInteractive(ButtonId id) const
    {
        switch (id) {
        case ButtonId::Primary:
            return state == core::RecordingOverlayState::Preparing ||
                   state == core::RecordingOverlayState::Recording ||
                   state == core::RecordingOverlayState::Paused;
        case ButtonId::Secondary:
            return state != core::RecordingOverlayState::Finishing;
        case ButtonId::Quality:
        case ButtonId::Codec:
        case ButtonId::Audio:
            return state == core::RecordingOverlayState::Preparing &&
                   (id != ButtonId::Audio || supportsAudio());
        case ButtonId::Mouse:
        case ButtonId::Keyboard:
            return state != core::RecordingOverlayState::Finishing;
        case ButtonId::None:
            return false;
        }
        return false;
    }

    const char *tr(const char *zh, const char *en) const
    {
        return chinese ? zh : en;
    }

    const char *qualityLabelZh(core::RecordingQuality value) const
    {
        switch (value) {
        case core::RecordingQuality::Original:
            return "原始";
        case core::RecordingQuality::High:
            return "高";
        case core::RecordingQuality::Low:
            return "低";
        case core::RecordingQuality::Medium:
        default:
            return "中";
        }
    }

    const char *qualityLabelEn(core::RecordingQuality value) const
    {
        switch (value) {
        case core::RecordingQuality::Original:
            return "Orig";
        case core::RecordingQuality::High:
            return "High";
        case core::RecordingQuality::Low:
            return "Low";
        case core::RecordingQuality::Medium:
        default:
            return "Med";
        }
    }

    std::string primaryLabel() const
    {
        switch (state) {
        case core::RecordingOverlayState::Preparing:
            return tr("开始", "Start");
        case core::RecordingOverlayState::Recording:
            return tr("暂停", "Pause");
        case core::RecordingOverlayState::Paused:
            return tr("继续", "Resume");
        case core::RecordingOverlayState::Finishing:
            break;
        }
        return tr("开始", "Start");
    }

    std::string secondaryLabel() const
    {
        if (state == core::RecordingOverlayState::Preparing) {
            return tr("取消", "Cancel");
        }
        return tr("结束", "Stop");
    }

    std::string qualityLabel() const
    {
        if (chinese) {
            return std::string("画质: ") + qualityLabelZh(options.quality);
        }
        return std::string("Quality: ") + qualityLabelEn(options.quality);
    }

    std::string codecLabel() const
    {
        return options.codec == core::RecordingCodec::H265 ? "H.265" : "H.264";
    }

    std::string audioLabel() const
    {
        if (!supportsAudio()) {
            return tr("声音: 不支持", "Audio: N/A");
        }
        const char *zh = "无";
        const char *en = "None";
        switch (options.audioSource) {
        case core::RecordingAudioSource::System:
            zh = "系统";
            en = "System";
            break;
        case core::RecordingAudioSource::Microphone:
            zh = "麦克风";
            en = "Mic";
            break;
        case core::RecordingAudioSource::SystemAndMicrophone:
            zh = "混合";
            en = "Mixed";
            break;
        case core::RecordingAudioSource::None:
        default:
            break;
        }
        return std::string(tr("声音: ", "Audio: ")) + (chinese ? zh : en);
    }

    std::string mouseLabel() const
    {
        return std::string(tr("鼠标光点: ", "Mouse dot: ")) +
               tr(options.mouseHighlight ? "开" : "关",
                  options.mouseHighlight ? "On" : "Off");
    }

    std::string keyboardLabel() const
    {
        return std::string(tr("键盘显示: ", "Keys: ")) +
               tr(options.keyboardDisplay ? "开" : "关",
                  options.keyboardDisplay ? "On" : "Off");
    }

    static void borderPaint(Rid, RPainter *painter, float width, float height,
                            void *userData)
    {
        (void)userData;
        constexpr float red = 235.0f / 255.0f;
        constexpr float green = 45.0f / 255.0f;
        constexpr float blue = 45.0f / 255.0f;
        Rdraw_rect(painter, 0.0f, 0.0f, width, 3.0f, 0.0f, red, green, blue,
                   1.0f);
        Rdraw_rect(painter, 0.0f, height - 3.0f, width, 3.0f, 0.0f, red, green,
                   blue, 1.0f);
        Rdraw_rect(painter, 0.0f, 3.0f, 3.0f, height - 6.0f, 0.0f, red, green,
                   blue, 1.0f);
        Rdraw_rect(painter, width - 3.0f, 3.0f, 3.0f, height - 6.0f, 0.0f, red,
                   green, blue, 1.0f);
    }

    static void barPaint(Rid, RPainter *painter, float width, float height,
                         void *userData)
    {
        auto *self = static_cast<SharedState *>(userData);
        if (!self) {
            return;
        }
        const float radius = self->scaled(8.0f);
        Rdraw_rect(painter, 0.0f, 0.0f, width, height, radius, 30.0f / 255.0f,
                   30.0f / 255.0f, 34.0f / 255.0f, 0.97f);
        Rdraw_rect_outline(painter, 0.0f, 0.0f, width, height, radius,
                           self->scaled(1.0f), 72.0f / 255.0f, 72.0f / 255.0f,
                           78.0f / 255.0f, 1.0f);

        const Layout l = self->layout();
        const float fontSize = self->scaled(12.5f);

        // Status dot and elapsed timer.
        const float dotColor[3] = {
            self->state == core::RecordingOverlayState::Paused ? 240.0f / 255.0f
            : self->state == core::RecordingOverlayState::Preparing
                ? 80.0f / 255.0f
                : 235.0f / 255.0f,
            self->state == core::RecordingOverlayState::Paused ? 180.0f / 255.0f
            : self->state == core::RecordingOverlayState::Preparing
                ? 150.0f / 255.0f
                : 55.0f / 255.0f,
            self->state == core::RecordingOverlayState::Paused ? 50.0f / 255.0f
            : self->state == core::RecordingOverlayState::Preparing
                ? 255.0f / 255.0f
                : 55.0f / 255.0f};
        Rdraw_circle(painter, self->scaled(18.0f), self->scaled(22.0f),
                     self->scaled(5.0f), dotColor[0], dotColor[1], dotColor[2],
                     1.0f);

        const double elapsed = self->elapsedSeconds();
        const long long totalSeconds =
            static_cast<long long>(std::max(0.0, elapsed));
        char timeText[32]{};
        std::snprintf(timeText, sizeof(timeText), "%02lld:%02lld",
                      totalSeconds / 60, totalSeconds % 60);
        const bool paused = self->state == core::RecordingOverlayState::Paused;
        drawTextLeft(painter, timeText, self->scaled(30.0f), self->scaled(8.0f),
                     self->scaled(28.0f), self->scaled(14.0f),
                     paused ? 1.0f : 0.93f, paused ? 0.78f : 0.93f,
                     paused ? 0.35f : 0.94f, 1.0f);

        const auto drawButton = [&](const Rect &rect, const std::string &label,
                                    ButtonId id, float baseR, float baseG,
                                    float baseB) {
            const bool interactive = self->isInteractive(id);
            const bool hovered =
                interactive && self->hoveredButton == static_cast<int>(id);
            const float boost = hovered ? 0.14f : 0.0f;
            const float alpha = interactive ? 1.0f : 0.45f;
            Rdraw_rect(painter, rect.left, rect.top, rect.right - rect.left,
                       rect.bottom - rect.top, self->scaled(5.0f),
                       baseR + boost, baseG + boost, baseB + boost, alpha);
            if (id == ButtonId::Mouse || id == ButtonId::Keyboard) {
                const bool on = id == ButtonId::Mouse
                                    ? self->options.mouseHighlight
                                    : self->options.keyboardDisplay;
                if (on) {
                    Rdraw_rect_outline(
                        painter, rect.left, rect.top, rect.right - rect.left,
                        rect.bottom - rect.top, self->scaled(5.0f),
                        self->scaled(1.0f), 0.3f, 0.7f, 1.0f, 0.9f);
                }
            }
            drawTextCentered(painter, label, rect.left, rect.top,
                             rect.right - rect.left, rect.bottom - rect.top,
                             fontSize, 1.0f, 1.0f, 1.0f,
                             interactive ? 1.0f : 0.55f);
        };

        switch (self->state) {
        case core::RecordingOverlayState::Preparing:
            drawButton(l.primary, self->primaryLabel(), ButtonId::Primary,
                       0.16f, 0.45f, 0.92f);
            drawButton(l.secondary, self->secondaryLabel(), ButtonId::Secondary,
                       0.32f, 0.33f, 0.37f);
            break;
        case core::RecordingOverlayState::Recording:
            drawButton(l.primary, self->primaryLabel(), ButtonId::Primary,
                       0.72f, 0.48f, 0.12f);
            drawButton(l.secondary, self->secondaryLabel(), ButtonId::Secondary,
                       0.72f, 0.18f, 0.18f);
            break;
        case core::RecordingOverlayState::Paused:
            drawButton(l.primary, self->primaryLabel(), ButtonId::Primary,
                       0.16f, 0.52f, 0.3f);
            drawButton(l.secondary, self->secondaryLabel(), ButtonId::Secondary,
                       0.72f, 0.18f, 0.18f);
            break;
        case core::RecordingOverlayState::Finishing:
            drawButton(l.primary, self->primaryLabel(), ButtonId::Primary,
                       0.28f, 0.29f, 0.32f);
            drawButton(l.secondary, self->secondaryLabel(), ButtonId::Secondary,
                       0.28f, 0.29f, 0.32f);
            break;
        }

        drawButton(l.quality, self->qualityLabel(), ButtonId::Quality, 0.18f,
                   0.34f, 0.58f);
        drawButton(l.codec, self->codecLabel(), ButtonId::Codec, 0.18f, 0.34f,
                   0.58f);
        drawButton(l.audio, self->audioLabel(), ButtonId::Audio, 0.18f, 0.4f,
                   0.42f);
        drawButton(l.mouse, self->mouseLabel(), ButtonId::Mouse,
                   self->options.mouseHighlight ? 0.16f : 0.25f,
                   self->options.mouseHighlight ? 0.45f : 0.26f,
                   self->options.mouseHighlight ? 0.85f : 0.3f);
        drawButton(l.keyboard, self->keyboardLabel(), ButtonId::Keyboard,
                   self->options.keyboardDisplay ? 0.16f : 0.25f,
                   self->options.keyboardDisplay ? 0.45f : 0.26f,
                   self->options.keyboardDisplay ? 0.85f : 0.3f);
    }

    ButtonId hitTest(float x, float y) const
    {
        const Layout l = layout();
        if (rectContains(l.primary, x, y)) {
            return ButtonId::Primary;
        }
        if (rectContains(l.secondary, x, y)) {
            return ButtonId::Secondary;
        }
        if (rectContains(l.quality, x, y)) {
            return ButtonId::Quality;
        }
        if (rectContains(l.codec, x, y)) {
            return ButtonId::Codec;
        }
        if (rectContains(l.audio, x, y)) {
            return ButtonId::Audio;
        }
        if (rectContains(l.mouse, x, y)) {
            return ButtonId::Mouse;
        }
        if (rectContains(l.keyboard, x, y)) {
            return ButtonId::Keyboard;
        }
        return ButtonId::None;
    }

    void applyState(core::RecordingOverlayState newState)
    {
        if (state == newState) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (state == core::RecordingOverlayState::Recording &&
            newState != core::RecordingOverlayState::Recording)
        {
            accumulatedSeconds +=
                std::chrono::duration<double>(now - segmentStart).count();
        }
        if (newState == core::RecordingOverlayState::Recording) {
            segmentStart = now;
        }
        if (newState == core::RecordingOverlayState::Preparing) {
            accumulatedSeconds = 0.0;
            segmentStart = now;
        }
        state = newState;
    }

    double elapsedSeconds() const
    {
        if (state == core::RecordingOverlayState::Preparing) {
            return 0.0;
        }
        if (state == core::RecordingOverlayState::Recording) {
            return accumulatedSeconds +
                   std::chrono::duration<double>(
                       std::chrono::steady_clock::now() - segmentStart)
                       .count();
        }
        return accumulatedSeconds;
    }

    void notifyOptionsChanged()
    {
        if (callbacks.onOptionsChanged) {
            callbacks.onOptionsChanged(options);
        }
    }

    void handleButton(ButtonId id)
    {
        if (id == ButtonId::None || !isInteractive(id)) {
            return;
        }
        switch (id) {
        case ButtonId::Primary:
            if (state == core::RecordingOverlayState::Preparing) {
                if (callbacks.onStart) {
                    callbacks.onStart();
                }
            }
            else if (state == core::RecordingOverlayState::Recording) {
                applyState(core::RecordingOverlayState::Paused);
                if (callbacks.onPause) {
                    callbacks.onPause();
                }
            }
            else if (state == core::RecordingOverlayState::Paused) {
                applyState(core::RecordingOverlayState::Recording);
                if (callbacks.onResume) {
                    callbacks.onResume();
                }
            }
            break;
        case ButtonId::Secondary:
            if (state == core::RecordingOverlayState::Preparing) {
                auto callback = std::move(callbacks.onCancel);
                callbacks.onCancel = {};
                if (callback) {
                    callback();
                }
                doHide();
                return;
            }
            applyState(core::RecordingOverlayState::Finishing);
            if (callbacks.onStop) {
                callbacks.onStop();
            }
            break;
        case ButtonId::Quality: {
            int next = static_cast<int>(options.quality) + 1;
            if (next > static_cast<int>(core::RecordingQuality::Low)) {
                next = 0;
            }
            options.quality = static_cast<core::RecordingQuality>(next);
            notifyOptionsChanged();
            break;
        }
        case ButtonId::Codec:
            options.codec = options.codec == core::RecordingCodec::H264
                                ? core::RecordingCodec::H265
                                : core::RecordingCodec::H264;
            notifyOptionsChanged();
            break;
        case ButtonId::Audio: {
            int next = static_cast<int>(options.audioSource) + 1;
            if (next > static_cast<int>(
                           core::RecordingAudioSource::SystemAndMicrophone))
            {
                next = 0;
            }
            options.audioSource = static_cast<core::RecordingAudioSource>(next);
            notifyOptionsChanged();
            break;
        }
        case ButtonId::Mouse:
            options.mouseHighlight = !options.mouseHighlight;
            notifyOptionsChanged();
            break;
        case ButtonId::Keyboard:
            options.keyboardDisplay = !options.keyboardDisplay;
            notifyOptionsChanged();
            break;
        case ButtonId::None:
            break;
        }
        if (barWindow != R_INVALID_ID) {
            Rwindow_request_redraw(barWindow);
        }
    }

    static int barEvent(Rid, const REvent *event, void *userData)
    {
        auto *self = static_cast<SharedState *>(userData);
        if (!self || !event || !self->showing) {
            return R_FALSE;
        }
        switch (event->type) {
        case R_EVENT_MOUSE_MOVE: {
            if (self->dragging) {
                const auto cursor = core::cursorMonitorMetrics();
                if (cursor.cursorValid) {
                    const int newX = self->dragStartBarX +
                                     (cursor.cursorX - self->dragStartCursorX);
                    const int newY = self->dragStartBarY +
                                     (cursor.cursorY - self->dragStartCursorY);
                    self->barX = newX;
                    self->barY = newY;
                    if (self->barWindow != R_INVALID_ID) {
                        Rwindow_set_position(self->barWindow, newX, newY);
                    }
                }
                return R_TRUE;
            }
            const int hovered =
                static_cast<int>(self->hitTest(event->x, event->y));
            if (hovered != self->hoveredButton) {
                self->hoveredButton = hovered;
                if (self->barWidget != R_INVALID_ID) {
                    Rwidget_set_cursor(self->barWidget, hovered >= 0
                                                            ? R_CURSOR_HAND
                                                            : R_CURSOR_ARROW);
                }
                if (self->barWindow != R_INVALID_ID) {
                    Rwindow_request_redraw(self->barWindow);
                }
            }
            return R_TRUE;
        }
        case R_EVENT_MOUSE_DOWN: {
            if (event->button != R_MOUSE_LEFT) {
                return R_TRUE;
            }
            const ButtonId id = self->hitTest(event->x, event->y);
            if (id != ButtonId::None) {
                self->handleButton(id);
                return R_TRUE;
            }
            const auto cursor = core::cursorMonitorMetrics();
            if (cursor.cursorValid) {
                self->dragging = true;
                self->dragStartCursorX = cursor.cursorX;
                self->dragStartCursorY = cursor.cursorY;
                self->dragStartBarX = self->barX;
                self->dragStartBarY = self->barY;
            }
            return R_TRUE;
        }
        case R_EVENT_MOUSE_UP:
            self->dragging = false;
            return R_TRUE;
        default:
            break;
        }
        return R_FALSE;
    }

    static void timerTick(Rid, void *userData)
    {
        auto *self = static_cast<SharedState *>(userData);
        if (self && self->showing && self->barWindow != R_INVALID_ID &&
            self->state != core::RecordingOverlayState::Preparing &&
            self->state != core::RecordingOverlayState::Finishing)
        {
            Rwindow_request_redraw(self->barWindow);
        }
    }

    void destroyWindows()
    {
        if (timer != R_INVALID_ID) {
            Rtimer_destroy(timer);
            timer = R_INVALID_ID;
        }
        if (barWindow != R_INVALID_ID) {
            Rwindow_destroy(barWindow);
            barWindow = R_INVALID_ID;
            barWidget = R_INVALID_ID;
        }
        if (borderWindow != R_INVALID_ID) {
            Rwindow_destroy(borderWindow);
            borderWindow = R_INVALID_ID;
            borderWidget = R_INVALID_ID;
        }
        showing = false;
        hoveredButton = -1;
        dragging = false;
        callbacks = {};
    }

    void doShow(PendingShow pending)
    {
        destroyWindows();
        x = pending.x;
        y = pending.y;
        width = std::max(2, pending.width);
        height = std::max(2, pending.height);
        chinese = pending.chinese;
        format = pending.format;
        options = pending.options;
        callbacks = std::move(pending.callbacks);
        const auto metrics = core::cursorMonitorMetrics();
        scale = metrics.scale > 0.0f ? metrics.scale : 1.0f;
        state = core::RecordingOverlayState::Preparing;
        accumulatedSeconds = 0.0;
        segmentStart = std::chrono::steady_clock::now();
        hoveredButton = -1;
        dragging = false;

        borderWindow = Rwindow_create(
            "ZenVox Recording Border", width + 6, height + 6,
            R_WINDOW_BORDERLESS | R_WINDOW_HIDDEN | R_WINDOW_TRANSPARENT |
                R_WINDOW_TOOL | R_WINDOW_CLICK_THROUGH | R_WINDOW_NO_ACTIVATE |
                R_WINDOW_EXCLUDE_CAPTURE | R_WINDOW_PIXEL_EXACT);
        if (borderWindow != R_INVALID_ID) {
            Rwindow_set_position(borderWindow, x - 3, y - 3);
            Rwindow_set_clear_color(borderWindow, 0.0f, 0.0f, 0.0f, 0.0f);
            borderWidget = Rwidget_create(R_WIDGET_CUSTOM);
            Rcustom_set_paint_callback(borderWidget, &SharedState::borderPaint,
                                       this);
            Rwindow_set_content(borderWindow, borderWidget);
            Rwindow_show(borderWindow);
            Rwindow_set_topmost(borderWindow, R_TRUE);
        }

        const core::ScreenRect bounds = core::virtualScreenBounds();
        const int barWidth = static_cast<int>(std::lround(scaled(464.0f)));
        const int barHeight = static_cast<int>(std::lround(scaled(78.0f)));
        const int screenX = bounds.width > 0 ? bounds.x : x;
        const int screenY = bounds.height > 0 ? bounds.y : y;
        const int screenWidth = bounds.width > 0 ? bounds.width : barWidth;
        const int screenHeight = bounds.height > 0 ? bounds.height : barHeight;
        barX = std::clamp(x, screenX,
                          std::max(screenX, screenX + screenWidth - barWidth));
        barY = y - barHeight - static_cast<int>(scaled(10.0f));
        if (bounds.height > 0 && barY < screenY) {
            barY = y + height + static_cast<int>(scaled(10.0f));
        }
        barY =
            std::clamp(barY, screenY,
                       std::max(screenY, screenY + screenHeight - barHeight));

        barWindow =
            Rwindow_create("ZenVox Recording", barWidth, barHeight,
                           R_WINDOW_BORDERLESS | R_WINDOW_HIDDEN |
                               R_WINDOW_TOOL | R_WINDOW_NO_ACTIVATE |
                               R_WINDOW_EXCLUDE_CAPTURE | R_WINDOW_PIXEL_EXACT);
        if (barWindow != R_INVALID_ID) {
            Rwindow_set_position(barWindow, barX, barY);
            barWidget = Rwidget_create(R_WIDGET_CUSTOM);
            Rcustom_set_paint_callback(barWidget, &SharedState::barPaint, this);
            Rwidget_set_event_callback(barWidget, &SharedState::barEvent, this);
            Rwidget_set_cursor(barWidget, R_CURSOR_ARROW);
            Rwidget_set_focusable(barWidget, R_FALSE);
            Rwindow_set_content(barWindow, barWidget);
            Rwindow_show(barWindow);
            Rwindow_set_topmost(barWindow, R_TRUE);
        }
        showing = true;
        timer = Rtimer_create(0.2, R_TRUE, &SharedState::timerTick, this);
    }

    void doHide()
    {
        destroyWindows();
    }

    std::mutex mutex;
    std::optional<PendingShow> pendingShow;
    std::optional<core::RecordingOverlayState> pendingState;
    bool pendingHide = false;

    // UI-thread state.
    bool showing = false;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool chinese = true;
    core::RecordingFormat format = core::RecordingFormat::Mp4;
    core::ScreenRecordingOptions options;
    core::RecordingOverlayCallbacks callbacks;
    core::RecordingOverlayState state = core::RecordingOverlayState::Preparing;
    std::chrono::steady_clock::time_point segmentStart;
    double accumulatedSeconds = 0.0;
    float scale = 1.0f;
    int hoveredButton = -1;
    bool dragging = false;
    int dragStartCursorX = 0;
    int dragStartCursorY = 0;
    int dragStartBarX = 0;
    int dragStartBarY = 0;
    int barX = 0;
    int barY = 0;
    Rid borderWindow = R_INVALID_ID;
    Rid borderWidget = R_INVALID_ID;
    Rid barWindow = R_INVALID_ID;
    Rid barWidget = R_INVALID_ID;
    Rid timer = R_INVALID_ID;
};

class RavenRecordingOverlay final : public core::RecordingOverlay
{
public:
    RavenRecordingOverlay() : m_state(std::make_shared<SharedState>())
    {
    }

    ~RavenRecordingOverlay() override
    {
        m_state->requestHide();
    }

    void show(int x, int y, int width, int height, bool chinese,
              core::RecordingFormat format,
              const core::ScreenRecordingOptions &options,
              core::RecordingOverlayCallbacks callbacks) override
    {
        m_state->requestShow(x, y, width, height, chinese, format, options,
                             std::move(callbacks));
    }

    void setState(core::RecordingOverlayState state) override
    {
        m_state->requestState(state);
    }

    void hide() override
    {
        m_state->requestHide();
    }

private:
    std::shared_ptr<SharedState> m_state;
};
} // namespace

std::unique_ptr<core::RecordingOverlay> createRavenRecordingOverlay()
{
    return std::make_unique<RavenRecordingOverlay>();
}
} // namespace zenny::gui
