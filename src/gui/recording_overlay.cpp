#include "raven_overlays.h"

#include "../core/recording_overlay.h"
#include "../core/screenshot.h"

#include <Raven.h>

#include <algorithm>
#include <chrono>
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

struct PendingShow
{
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool chinese = true;
    std::function<void()> onStop;
};

class RavenRecordingOverlay;

class SharedState final : public std::enable_shared_from_this<SharedState>
{
public:
    void requestShow(int x, int y, int width, int height, bool chinese,
                     std::function<void()> onStop)
    {
        {
            std::lock_guard lock(mutex);
            pendingShow =
                PendingShow{x, y, width, height, chinese, std::move(onStop)};
            pendingHide = false;
        }
        postCommand();
    }

    void requestHide()
    {
        {
            std::lock_guard lock(mutex);
            pendingShow.reset();
            pendingHide = true;
        }
        postCommand();
    }

private:
    friend class RavenRecordingOverlay;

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
        bool hide = false;
        {
            std::lock_guard lock(mutex);
            if (pendingHide) {
                hide = true;
                pendingHide = false;
                pendingShow.reset();
            }
            else if (pendingShow) {
                show = std::move(*pendingShow);
                pendingShow.reset();
            }
        }
        if (hide) {
            doHide();
        }
        else if (show) {
            doShow(std::move(*show));
        }
    }

    static void borderPaint(Rid, RPainter *painter, float width, float height,
                            void *userData)
    {
        (void)userData;
        (void)width;
        (void)height;
        constexpr float red = 235.0f / 255.0f;
        constexpr float green = 45.0f / 255.0f;
        constexpr float blue = 45.0f / 255.0f;
        // The window is 3 physical pixels larger than the recorded region on
        // every side; only these four strips are drawn, the rest stays clear.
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
        Rdraw_rect(painter, 0.0f, 0.0f, width, height, 0.0f, 30.0f / 255.0f,
                   30.0f / 255.0f, 34.0f / 255.0f, 1.0f);
        Rdraw_rect_outline(painter, 0.0f, 0.0f, width, height, 0.0f, 1.0f,
                           70.0f / 255.0f, 70.0f / 255.0f, 76.0f / 255.0f,
                           1.0f);
        Rdraw_circle(painter, 18.0f, height * 0.5f, 6.0f, 235.0f / 255.0f,
                     55.0f / 255.0f, 55.0f / 255.0f, 1.0f);
        const auto elapsedMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - self->start)
                .count();
        const long long totalSeconds = std::max<long long>(0, elapsedMs / 1000);
        char timeText[32]{};
        std::snprintf(timeText, sizeof(timeText), "%02lld:%02lld",
                      totalSeconds / 60, totalSeconds % 60);
        drawTextLeft(painter, timeText, 32.0f, 0.0f, height, 14.0f,
                     240.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 1.0f);

        const float buttonLeft = 118.0f;
        const float buttonTop = 5.0f;
        const float buttonRight = width - 6.0f;
        const float buttonBottom = height - 5.0f;
        const float buttonWidth = std::max(0.0f, buttonRight - buttonLeft);
        const float buttonHeight = std::max(0.0f, buttonBottom - buttonTop);
        Rdraw_rect(painter, buttonLeft, buttonTop, buttonWidth, buttonHeight,
                   0.0f, self->stopHover ? 255.0f / 255.0f : 205.0f / 255.0f,
                   self->stopHover ? 80.0f / 255.0f : 45.0f / 255.0f,
                   45.0f / 255.0f, 1.0f);
        const std::string stopText = self->chinese ? "停止" : "Stop";
        drawTextCentered(painter, stopText, buttonLeft, buttonTop, buttonWidth,
                         buttonHeight, 14.0f, 1.0f, 1.0f, 1.0f, 1.0f);
    }

    static bool pointInStopButton(float x, float y)
    {
        return x >= 118.0f && x <= 196.0f - 6.0f && y >= 5.0f &&
               y <= 40.0f - 5.0f;
    }

    static int barEvent(Rid, const REvent *event, void *userData)
    {
        auto *self = static_cast<SharedState *>(userData);
        if (!self || !event || !self->showing) {
            return R_FALSE;
        }
        switch (event->type) {
        case R_EVENT_MOUSE_MOVE: {
            const bool hovered = pointInStopButton(event->x, event->y);
            if (hovered != self->stopHover) {
                self->stopHover = hovered;
                Rwindow_request_redraw(self->barWindow);
            }
            return R_TRUE;
        }
        case R_EVENT_MOUSE_DOWN: {
            if (event->button == R_MOUSE_LEFT &&
                pointInStopButton(event->x, event->y))
            {
                auto callback = std::move(self->onStop);
                self->onStop = {};
                if (callback) {
                    callback();
                }
            }
            return R_TRUE;
        }
        case R_EVENT_MOUSE_UP:
            return R_TRUE;
        default:
            break;
        }
        return R_FALSE;
    }

    static void timerTick(Rid, void *userData)
    {
        auto *self = static_cast<SharedState *>(userData);
        if (self && self->showing && self->barWindow != R_INVALID_ID) {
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
        stopHover = false;
        onStop = {};
    }

    void doShow(PendingShow pending)
    {
        destroyWindows();
        x = pending.x;
        y = pending.y;
        width = std::max(2, pending.width);
        height = std::max(2, pending.height);
        chinese = pending.chinese;
        onStop = std::move(pending.onStop);
        stopHover = false;
        start = std::chrono::steady_clock::now();

        borderWindow = Rwindow_create(
            "Zenny Recording Border", width + 6, height + 6,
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
        constexpr int barWidth = 196;
        constexpr int barHeight = 40;
        const int screenX = bounds.width > 0 ? bounds.x : x;
        const int screenY = bounds.height > 0 ? bounds.y : y;
        const int screenWidth = bounds.width > 0 ? bounds.width : barWidth;
        const int screenHeight = bounds.height > 0 ? bounds.height : barHeight;
        int barX = std::clamp(
            x, screenX, std::max(screenX, screenX + screenWidth - barWidth));
        int barY = y - barHeight - 10;
        if (bounds.height > 0 && barY < screenY) {
            barY = y + height + 10;
        }
        barY =
            std::clamp(barY, screenY,
                       std::max(screenY, screenY + screenHeight - barHeight));

        barWindow = Rwindow_create("Zenny Recording", barWidth, barHeight,
                                   R_WINDOW_BORDERLESS | R_WINDOW_HIDDEN |
                                       R_WINDOW_TOOL | R_WINDOW_NO_ACTIVATE |
                                       R_WINDOW_PIXEL_EXACT);
        if (barWindow != R_INVALID_ID) {
            Rwindow_set_position(barWindow, barX, barY);
            barWidget = Rwidget_create(R_WIDGET_CUSTOM);
            Rcustom_set_paint_callback(barWidget, &SharedState::barPaint, this);
            Rwidget_set_event_callback(barWidget, &SharedState::barEvent, this);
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
    bool pendingHide = false;

    // UI-thread state.
    bool showing = false;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool chinese = true;
    std::function<void()> onStop;
    std::chrono::steady_clock::time_point start;
    bool stopHover = false;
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
              std::function<void()> onStop) override
    {
        m_state->requestShow(x, y, width, height, chinese, std::move(onStop));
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
