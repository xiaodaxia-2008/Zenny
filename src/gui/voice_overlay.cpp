#include "raven_overlays.h"

#include <Raven.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace zenny::gui
{
namespace
{
constexpr float kBaseWidth = 340.0f;
constexpr float kBaseHeight = 64.0f;
constexpr float kBaseRadius = 14.0f;
constexpr float kBaseBottomMargin = 32.0f;
constexpr double kBlinkInterval = 0.05;
constexpr double kPi = 3.14159265358979323846;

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

void drawTextVerticallyCentered(RPainter *painter, const std::string &text,
                                float x, float y, float height, float size,
                                float r, float g, float b, float a)
{
    if (text.empty()) {
        return;
    }
    float textWidth = 0.0f;
    float textHeight = 0.0f;
    measureText(text, size, textWidth, textHeight);
    Rdraw_text(painter, R_INVALID_ID, size, x, y + (height - textHeight) * 0.5f,
               text.c_str(), r, g, b, a);
}

struct Command
{
    enum class Type
    {
        Show,
        HideAfter,
        Hide,
    };

    Type type = Type::Show;
    core::OverlayContent content;
    int delayMs = 0;
};

class RavenVoiceOverlay;

class SharedState final : public std::enable_shared_from_this<SharedState>
{
public:
    void requestShow(const core::OverlayContent &content)
    {
        {
            std::lock_guard lock(mutex);
            pending.push_back(Command{Command::Type::Show, content, 0});
        }
        postCommands();
    }

    void requestHideAfter(int milliseconds)
    {
        {
            std::lock_guard lock(mutex);
            pending.push_back(Command{
                Command::Type::HideAfter, {}, std::max(0, milliseconds)});
        }
        postCommands();
    }

    void requestHide()
    {
        {
            std::lock_guard lock(mutex);
            pending.push_back(Command{Command::Type::Hide, {}, 0});
        }
        postCommands();
    }

private:
    friend class RavenVoiceOverlay;

    static void commandTaskEntry(void *data)
    {
        std::unique_ptr<std::shared_ptr<SharedState>> holder(
            static_cast<std::shared_ptr<SharedState> *>(data));
        if (holder && *holder) {
            (*holder)->drainCommands();
        }
    }

    void postCommands()
    {
        auto *holder = new std::shared_ptr<SharedState>(shared_from_this());
        Rtask_post(&SharedState::commandTaskEntry, holder);
    }

    void drainCommands()
    {
        std::vector<Command> commands;
        {
            std::lock_guard lock(mutex);
            commands.swap(pending);
        }
        for (auto &command : commands) {
            switch (command.type) {
            case Command::Type::Show:
                applyShow(command.content);
                break;
            case Command::Type::HideAfter:
                applyHideAfter(command.delayMs);
                break;
            case Command::Type::Hide:
                hideWindow();
                break;
            }
        }
    }

    static void paintEntry(Rid, RPainter *painter, float width, float height,
                           void *userData)
    {
        auto *self = static_cast<SharedState *>(userData);
        if (self) {
            self->paint(painter, width, height);
        }
    }

    static void blinkTimerEntry(Rid, void *userData)
    {
        auto *self = static_cast<SharedState *>(userData);
        if (self && self->busy) {
            ++self->blinkTick;
            self->invalidate();
        }
    }

    static void hideTimerEntry(Rid, void *userData)
    {
        auto *self = static_cast<SharedState *>(userData);
        if (self) {
            self->hideTimer = R_INVALID_ID;
            self->hideWindow();
        }
    }

    void invalidate()
    {
        if (window != R_INVALID_ID) {
            Rwindow_request_redraw(window);
        }
    }

    void stopBlinkTimer()
    {
        if (blinkTimer != R_INVALID_ID) {
            Rtimer_destroy(blinkTimer);
            blinkTimer = R_INVALID_ID;
        }
    }

    void stopHideTimer()
    {
        if (hideTimer != R_INVALID_ID) {
            Rtimer_destroy(hideTimer);
            hideTimer = R_INVALID_ID;
        }
    }

    void applyShow(const core::OverlayContent &next)
    {
        stopHideTimer();
        content = next;
        const float clampedOpacity =
            std::clamp(static_cast<float>(content.opacity), 0.15f, 1.0f);
        if (!content.busy) {
            busy = false;
            stopBlinkTimer();
        }
        else if (!busy) {
            busy = true;
            blinkTick = 0;
            if (blinkTimer == R_INVALID_ID) {
                blinkTimer = Rtimer_create(kBlinkInterval, R_TRUE,
                                           &SharedState::blinkTimerEntry, this);
            }
        }

        const bool needShow = !windowVisible;
        if (window == R_INVALID_ID) {
            window = Rwindow_create(
                "ZenVox Voice Overlay", static_cast<int>(kBaseWidth),
                static_cast<int>(kBaseHeight),
                R_WINDOW_BORDERLESS | R_WINDOW_HIDDEN | R_WINDOW_TRANSPARENT |
                    R_WINDOW_TOOL | R_WINDOW_NO_ACTIVATE |
                    R_WINDOW_CLICK_THROUGH | R_WINDOW_PIXEL_EXACT);
            if (window == R_INVALID_ID) {
                return;
            }
            Rwindow_set_clear_color(window, 0.0f, 0.0f, 0.0f, 0.0f);
            widget = Rwidget_create(R_WIDGET_CUSTOM);
            Rcustom_set_paint_callback(widget, &SharedState::paintEntry, this);
            Rwindow_set_content(window, widget);
        }
        if (needShow) {
            positionWindow();
            Rwindow_show(window);
            Rwindow_set_topmost(window, R_TRUE);
            windowVisible = true;
        }
        Rwindow_set_opacity(window, clampedOpacity);
        invalidate();
    }

    void applyHideAfter(int milliseconds)
    {
        stopHideTimer();
        if (milliseconds <= 0) {
            hideWindow();
            return;
        }
        hideTimer = Rtimer_create(static_cast<double>(milliseconds) / 1000.0,
                                  R_FALSE, &SharedState::hideTimerEntry, this);
    }

    void hideWindow()
    {
        stopHideTimer();
        busy = false;
        stopBlinkTimer();
        if (window != R_INVALID_ID && windowVisible) {
            Rwindow_hide(window);
        }
        windowVisible = false;
    }

    void positionWindow()
    {
        core::ScreenMetrics metrics = core::cursorMonitorMetrics();
        if (metrics.workArea.width <= 0 || metrics.workArea.height <= 0) {
            metrics.workArea = core::virtualScreenBounds();
        }
        if (metrics.workArea.width <= 0 || metrics.workArea.height <= 0) {
            metrics.workArea = core::ScreenRect{0, 0, 1920, 1080};
        }
        if (!(metrics.scale > 0.0f)) {
            metrics.scale = 1.0f;
        }
        dpiScale = metrics.scale;
        const int width = static_cast<int>(std::lround(kBaseWidth * dpiScale));
        const int height =
            static_cast<int>(std::lround(kBaseHeight * dpiScale));
        const int margin =
            static_cast<int>(std::lround(kBaseBottomMargin * dpiScale));
        int x = metrics.workArea.x + (metrics.workArea.width - width) / 2;
        if (x < metrics.workArea.x + 8) {
            x = metrics.workArea.x + 8;
        }
        const int y = std::max(metrics.workArea.y + 8,
                               metrics.workArea.y + metrics.workArea.height -
                                   height - margin);
        Rwindow_set_position(window, x, y);
        Rwindow_set_size(window, width, height);
    }

    void paint(RPainter *painter, float width, float height)
    {
        (void)width;
        (void)height;
        const float scale = dpiScale;
        const float w = kBaseWidth * scale;
        const float h = kBaseHeight * scale;
        const float radius = kBaseRadius * scale;
        const float padX = 14.0f * scale;
        const float dotSize = 8.0f * scale;
        const float maxTitleWidth = 74.0f * scale;

        Rdraw_rect(painter, 0.0f, 0.0f, w, h, radius, 45.0f / 255.0f,
                   45.0f / 255.0f, 48.0f / 255.0f, 1.0f);
        Rdraw_rect_outline(painter, 0.0f, 0.0f, w, h, radius, 1.0f * scale,
                           82.0f / 255.0f, 82.0f / 255.0f, 88.0f / 255.0f,
                           1.0f);

        double pulse = 1.0;
        if (content.busy) {
            const double phase =
                static_cast<double>(blinkTick % 24) / 24.0 * 2.0 * kPi;
            pulse = 0.25 + 0.75 * (0.5 - 0.5 * std::cos(phase));
        }
        const float dotR =
            content.busy ? static_cast<float>(90.0 + 150.0 * pulse) / 255.0f
                         : 96.0f / 255.0f;
        const float dotG =
            content.busy ? static_cast<float>(180.0 + 60.0 * pulse) / 255.0f
                         : 200.0f / 255.0f;
        const float dotB =
            content.busy ? static_cast<float>(120.0 + 135.0 * pulse) / 255.0f
                         : 140.0f / 255.0f;
        Rdraw_circle(painter, padX + dotSize * 0.5f, h * 0.5f, dotSize * 0.5f,
                     dotR, dotG, dotB, 1.0f);

        const float titleLeft = padX + dotSize + 8.0f * scale;
        float titleWidth = 0.0f;
        const float titleSize = 18.0f * scale;
        if (!content.title.empty()) {
            const float measuredTitle =
                measureTextWidth(content.title, titleSize);
            titleWidth = std::min(maxTitleWidth, measuredTitle + 8.0f * scale);
            const float titleAlpha =
                content.busy
                    ? static_cast<float>(110.0 + 130.0 * pulse) / 255.0f
                    : 230.0f / 255.0f;
            Rdraw_push_clip_rect(painter, titleLeft, 0.0f, titleWidth, h);
            drawTextVerticallyCentered(painter, content.title, titleLeft, 0.0f,
                                       h, titleSize, titleAlpha, titleAlpha,
                                       titleAlpha, 1.0f);
            Rdraw_pop_clip_rect(painter);
        }

        const float detailLeft = titleLeft + titleWidth;
        const float detailRight = w - padX;
        const float detailWidth = std::max(0.0f, detailRight - detailLeft);
        const float detailSize = 14.0f * scale;
        if (!content.detail.empty() && detailWidth > 0.0f) {
            const float measuredDetail =
                measureTextWidth(content.detail, detailSize);
            const float detailX = measuredDetail > detailWidth
                                      ? detailRight - measuredDetail
                                      : detailLeft;
            Rdraw_push_clip_rect(painter, detailLeft, 0.0f, detailWidth, h);
            drawTextVerticallyCentered(painter, content.detail, detailX, 0.0f,
                                       h, detailSize, 232.0f / 255.0f,
                                       232.0f / 255.0f, 236.0f / 255.0f, 1.0f);
            Rdraw_pop_clip_rect(painter);
        }
    }

    std::mutex mutex;
    std::vector<Command> pending;

    // UI-thread state.
    Rid window = R_INVALID_ID;
    Rid widget = R_INVALID_ID;
    bool windowVisible = false;
    core::OverlayContent content;
    bool busy = false;
    unsigned int blinkTick = 0;
    float dpiScale = 1.0f;
    Rid blinkTimer = R_INVALID_ID;
    Rid hideTimer = R_INVALID_ID;
};

class RavenVoiceOverlay final : public core::VoiceOverlay
{
public:
    RavenVoiceOverlay() : m_state(std::make_shared<SharedState>())
    {
    }

    ~RavenVoiceOverlay() override
    {
        m_state->requestHide();
    }

    void show(const core::OverlayContent &content) override
    {
        m_state->requestShow(content);
    }

    void hideAfter(int milliseconds) override
    {
        m_state->requestHideAfter(milliseconds);
    }

    void hide() override
    {
        m_state->requestHide();
    }

private:
    std::shared_ptr<SharedState> m_state;
};
} // namespace

std::unique_ptr<core::VoiceOverlay> createRavenVoiceOverlay()
{
    return std::make_unique<RavenVoiceOverlay>();
}
} // namespace zenny::gui
