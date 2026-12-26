#include "voice_call_overlay.h"

#include "../core/screenshot.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace zenny::gui
{
namespace
{
constexpr float kWindowWidth = 440.0f;
constexpr float kWindowHeight = 70.0f;
constexpr float kTopMargin = 14.0f;
constexpr int kOverlayWaveBars = 20;

constexpr const char *kStopSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="currentColor" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><rect x="7" y="7" width="10" height="10" rx="2"/></svg>)";
constexpr const char *kRestoreSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><polyline points="15 3 21 3 21 9"/><polyline points="9 21 3 21 3 15"/><line x1="21" y1="3" x2="14" y2="10"/><line x1="3" y1="21" x2="10" y2="14"/></svg>)";

Rid createSvgTexture(const char *svg)
{
    return Rtexture_create_from_svg(svg, std::strlen(svg), 0.0f);
}
} // namespace

void paintVoiceWave(RPainter *painter, float width, float height,
                    const VoiceWaveState &state, int barCount)
{
    if (!painter || barCount < 2 || width <= 8.0f || height <= 4.0f) {
        return;
    }
    constexpr float kBarWidth = 3.5f;
    constexpr float kGap = 5.0f;
    const float maxTotal = width - 4.0f;
    const float naturalTotal = static_cast<float>(barCount) * kBarWidth +
                               static_cast<float>(barCount - 1) * kGap;
    const float scale =
        naturalTotal > maxTotal ? (maxTotal / naturalTotal) : 1.0f;
    const float barW = kBarWidth * scale;
    const float gap = kGap * scale;
    const float totalW = static_cast<float>(barCount) * barW +
                         static_cast<float>(barCount - 1) * gap;
    const float startX = std::max(0.0f, (width - totalW) * 0.5f);
    const float cy = height * 0.5f;
    const float maxHalf = (height - 4.0f) * 0.5f;
    for (int i = 0; i < barCount; ++i) {
        const float t =
            static_cast<float>(i) / static_cast<float>(barCount - 1);
        const float env = std::sin(t * 3.14159265f);
        float norm = 0.14f;
        float alpha = state.a * 0.55f;
        if (state.mode == 0) {
            // Listening: gentle idle ripple boosted by live mic level.
            const float idle =
                0.14f + 0.10f * std::sin(state.phase * 0.7f + i * 0.45f);
            const float mic =
                state.level *
                (0.55f + 0.45f * std::abs(std::sin(state.phase + i * 0.55f)));
            norm =
                std::clamp((idle + mic) * (0.35f + 0.65f * env), 0.12f, 1.0f);
            alpha =
                state.a * std::clamp(0.45f + state.level * 0.55f, 0.45f, 1.0f);
        }
        else if (state.mode == 1) {
            // Hearing user speak: lively accent waveform.
            const float wave =
                0.28f +
                std::max(0.35f, state.level) *
                    (0.45f + 0.55f * std::abs(std::sin(state.phase * 1.4f +
                                                       i * 0.62f)));
            norm = std::clamp(wave * (0.30f + 0.70f * env), 0.16f, 1.0f);
            alpha = state.a;
        }
        else if (state.mode == 2) {
            // Recognizing / Thinking: calm traveling pulse wave.
            const float wave =
                0.18f +
                0.38f * std::pow(0.5f + 0.5f * std::sin(state.phase * 0.9f -
                                                        i * 0.38f),
                                 2.0f);
            norm = std::clamp(wave * (0.4f + 0.6f * env), 0.14f, 0.85f);
            alpha = state.a * 0.72f;
        }
        else {
            // Speaking (TTS playback): energetic harmonic wave.
            const float wave =
                0.22f +
                0.76f *
                    (0.5f + 0.5f * std::sin(state.phase * 1.7f + i * 0.52f) *
                                std::cos(state.phase * 0.9f - i * 0.27f));
            norm = std::clamp(wave * (0.28f + 0.72f * env), 0.16f, 1.0f);
            alpha = state.a;
        }
        const float halfH = std::max(2.0f, norm * maxHalf);
        const float x = startX + static_cast<float>(i) * (barW + gap);
        Rdraw_rect(painter, x, cy - halfH, barW, halfH * 2.0f, barW * 0.5f,
                   state.r, state.g, state.b, alpha);
    }
}

VoiceCallOverlay::~VoiceCallOverlay()
{
    if (m_window != R_INVALID_ID) {
        Rwindow_destroy(m_window);
        m_window = R_INVALID_ID;
    }
    if (m_stopTexture != R_INVALID_ID) {
        Rtexture_destroy(m_stopTexture);
        m_stopTexture = R_INVALID_ID;
    }
    if (m_restoreTexture != R_INVALID_ID) {
        Rtexture_destroy(m_restoreTexture);
        m_restoreTexture = R_INVALID_ID;
    }
}

void VoiceCallOverlay::setCallbacks(std::function<void()> onStop,
                                    std::function<void()> onInterrupt,
                                    std::function<void()> onRestoreWindow)
{
    m_onStop = std::move(onStop);
    m_onInterrupt = std::move(onInterrupt);
    m_onRestoreWindow = std::move(onRestoreWindow);
}

void VoiceCallOverlay::ensureCreated()
{
    if (m_window != R_INVALID_ID) {
        return;
    }
    m_window = Rwindow_create(
        "ZenVox Voice Call Overlay", static_cast<int>(kWindowWidth),
        static_cast<int>(kWindowHeight),
        R_WINDOW_BORDERLESS | R_WINDOW_HIDDEN | R_WINDOW_TRANSPARENT |
            R_WINDOW_TOOL | R_WINDOW_NO_ACTIVATE | R_WINDOW_NO_RESIZE);
    if (m_window == R_INVALID_ID) {
        return;
    }
    Rwindow_set_clear_color(m_window, 0.0f, 0.0f, 0.0f, 0.0f);

    m_stopTexture = createSvgTexture(kStopSvg);
    m_restoreTexture = createSvgTexture(kRestoreSvg);

    Rid outer = Rwidget_create(R_WIDGET_VBOX);

    m_pill = Rwidget_create(R_WIDGET_BORDER);
    Rborder_set_padding(m_pill, 16.0f, 8.0f, 10.0f, 8.0f);
    Rborder_set_corner_radius(m_pill, 26.0f, 26.0f, 26.0f, 26.0f);
    Rwidget_set_size(m_pill, -1.0f, 52.0f);
    Rslot_set_halign(m_pill, R_HALIGN_FILL);
    Rwidget_set_window_drag(m_pill, R_TRUE);

    Rid row = Rwidget_create(R_WIDGET_HBOX);
    Rpanel_set_spacing(row, 8.0f);
    Rwidget_set_window_drag(row, R_TRUE);

    m_statusLabel = Rlabel_create(Rtr("chat.voice_call.listening"));
    Rlabel_set_text_size(m_statusLabel, 12.5f);
    Rwidget_set_size(m_statusLabel, 84.0f, -1.0f);
    Rslot_set_valign(m_statusLabel, R_VALIGN_CENTER);
    Rwidget_set_window_drag(m_statusLabel, R_TRUE);
    Rwidget_add_child(row, m_statusLabel);

    m_wave = Rwidget_create(R_WIDGET_CUSTOM);
    Rwidget_set_size(m_wave, -1.0f, 30.0f);
    Rslot_set_fill(m_wave, 1.0f);
    Rslot_set_valign(m_wave, R_VALIGN_CENTER);
    Rwidget_set_window_drag(m_wave, R_TRUE);
    Rcustom_set_paint_callback(m_wave, &VoiceCallOverlay::wavePaintEntry, this);
    Rwidget_add_child(row, m_wave);

    m_interruptBtn = Rbutton_create(Rtr("chat.voice_call.interrupt"));
    Rbutton_set_style(m_interruptBtn, R_BUTTON_FLAT);
    Rslot_set_valign(m_interruptBtn, R_VALIGN_CENTER);
    Rwidget_set_visibility(m_interruptBtn, R_COLLAPSED);
    Rbutton_set_clicked_callback(
        m_interruptBtn, &VoiceCallOverlay::interruptClickedEntry, this);
    Rwidget_add_child(row, m_interruptBtn);

    m_restoreBtn = Rwidget_create(R_WIDGET_BUTTON);
    Rbutton_set_style(m_restoreBtn, R_BUTTON_FLAT);
    Rwidget_set_size(m_restoreBtn, 32.0f, 32.0f);
    Rwidget_set_metric(m_restoreBtn, R_METRIC_PADDING_X, 8.5f);
    Rwidget_set_metric(m_restoreBtn, R_METRIC_PADDING_Y, 8.5f);
    Rwidget_set_metric(m_restoreBtn, R_METRIC_CORNER_RADIUS, 16.0f);
    Rwidget_set_tooltip(m_restoreBtn, Rtr("chat.voice_call.restore_tip"));
    Rslot_set_valign(m_restoreBtn, R_VALIGN_CENTER);
    m_restoreIcon = Rwidget_create(R_WIDGET_IMAGE);
    Rwidget_set_size(m_restoreIcon, 15.0f, 15.0f);
    Rimage_set_tint_text(m_restoreIcon, R_TRUE);
    if (m_restoreTexture != R_INVALID_ID) {
        Rimage_set_texture(m_restoreIcon, m_restoreTexture);
    }
    Rwidget_add_child(m_restoreBtn, m_restoreIcon);
    Rbutton_set_clicked_callback(m_restoreBtn,
                                 &VoiceCallOverlay::restoreClickedEntry, this);
    Rwidget_add_child(row, m_restoreBtn);

    m_stopBtn = Rwidget_create(R_WIDGET_BUTTON);
    Rbutton_set_style(m_stopBtn, R_BUTTON_PRIMARY);
    Rwidget_set_size(m_stopBtn, 34.0f, 34.0f);
    Rwidget_set_metric(m_stopBtn, R_METRIC_PADDING_X, 9.0f);
    Rwidget_set_metric(m_stopBtn, R_METRIC_PADDING_Y, 9.0f);
    Rwidget_set_metric(m_stopBtn, R_METRIC_CORNER_RADIUS, 17.0f);
    Rwidget_set_tooltip(m_stopBtn, Rtr("chat.voice_call_stop_tip"));
    Rslot_set_valign(m_stopBtn, R_VALIGN_CENTER);
    m_stopIcon = Rwidget_create(R_WIDGET_IMAGE);
    Rwidget_set_size(m_stopIcon, 16.0f, 16.0f);
    Rimage_set_tint_text(m_stopIcon, R_TRUE);
    if (m_stopTexture != R_INVALID_ID) {
        Rimage_set_texture(m_stopIcon, m_stopTexture);
    }
    Rwidget_add_child(m_stopBtn, m_stopIcon);
    Rbutton_set_clicked_callback(m_stopBtn, &VoiceCallOverlay::stopClickedEntry,
                                 this);
    Rwidget_add_child(row, m_stopBtn);

    Rwidget_add_child(m_pill, row);
    Rwidget_add_child(outer, m_pill);
    Rslot_set_padding(m_pill, 10.0f, 6.0f, 10.0f, 10.0f);
    Rwindow_set_content(m_window, outer);
    applyTheme();
}

void VoiceCallOverlay::positionTopCenter()
{
    if (m_window == R_INVALID_ID) {
        return;
    }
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
    const float windowScale = Rwindow_get_scale(m_window);
    const float physScale = windowScale > 0.0f ? windowScale : metrics.scale;
    const int physW = static_cast<int>(std::lround(kWindowWidth * physScale));
    const int marginTop =
        static_cast<int>(std::lround(kTopMargin * metrics.scale));
    int x = metrics.workArea.x + (metrics.workArea.width - physW) / 2;
    if (x < metrics.workArea.x + 8) {
        x = metrics.workArea.x + 8;
    }
    const int y = metrics.workArea.y + marginTop;
    Rwindow_set_position(m_window, x, y);
    m_positioned = true;
}

void VoiceCallOverlay::applyTheme()
{
    if (m_pill != R_INVALID_ID) {
        float r = 0.98f, g = 0.98f, b = 0.98f, a = 1.0f;
        Rtheme_get_color(R_COLOR_INPUT, &r, &g, &b, &a);
        Rborder_set_material(m_pill, R_MATERIAL_SOLID);
        Rborder_set_background(m_pill, r, g, b, 0.97f);
        float br = 0.5f, bg = 0.5f, bb = 0.5f, ba = 1.0f;
        Rtheme_get_color(R_COLOR_BORDER, &br, &bg, &bb, &ba);
        Rborder_set_outline(m_pill, 1.0f, br, bg, bb, ba * 0.85f);
        Rborder_set_shadow(m_pill, 14.0f, 0.0f, 4.0f);
    }
    if (m_stopBtn != R_INVALID_ID) {
        Rwidget_set_color(m_stopBtn, R_COLOR_ACCENT, 0.90f, 0.25f, 0.25f, 1.0f);
        Rwidget_set_color(m_stopBtn, R_COLOR_ACCENT_HOVERED, 0.82f, 0.20f,
                          0.20f, 1.0f);
        Rwidget_set_color(m_stopBtn, R_COLOR_ACCENT_PRESSED, 0.72f, 0.16f,
                          0.16f, 1.0f);
        Rwidget_set_color(m_stopBtn, R_COLOR_ACCENT_TEXT, 1.0f, 1.0f, 1.0f,
                          1.0f);
    }
}

void VoiceCallOverlay::show()
{
    ensureCreated();
    if (m_window == R_INVALID_ID) {
        return;
    }
    if (!m_visible) {
        if (!m_positioned) {
            positionTopCenter();
        }
        applyTheme();
        Rwindow_show(m_window);
        Rwindow_set_topmost(m_window, R_TRUE);
        m_visible = true;
    }
}

void VoiceCallOverlay::hide()
{
    if (m_window != R_INVALID_ID && m_visible) {
        Rwindow_hide(m_window);
    }
    m_visible = false;
}

void VoiceCallOverlay::update(const char *statusText, bool showInterrupt,
                              const VoiceWaveState &waveState)
{
    m_waveState = waveState;
    if (!m_visible) {
        return;
    }
    if (m_statusLabel != R_INVALID_ID && statusText) {
        Rlabel_set_text(m_statusLabel, statusText);
    }
    if (m_interruptBtn != R_INVALID_ID) {
        Rwidget_set_visibility(m_interruptBtn,
                               showInterrupt ? R_VISIBLE : R_COLLAPSED);
    }
    if (m_wave != R_INVALID_ID) {
        Rwidget_invalidate(m_wave);
    }
}

void VoiceCallOverlay::refreshTheme()
{
    if (m_window == R_INVALID_ID) {
        return;
    }
    applyTheme();
    if (m_wave != R_INVALID_ID) {
        Rwidget_invalidate(m_wave);
    }
}

void VoiceCallOverlay::refreshLocale()
{
    if (m_interruptBtn != R_INVALID_ID) {
        Rbutton_set_text(m_interruptBtn, Rtr("chat.voice_call.interrupt"));
    }
    if (m_restoreBtn != R_INVALID_ID) {
        Rwidget_set_tooltip(m_restoreBtn, Rtr("chat.voice_call.restore_tip"));
    }
    if (m_stopBtn != R_INVALID_ID) {
        Rwidget_set_tooltip(m_stopBtn, Rtr("chat.voice_call_stop_tip"));
    }
}

void VoiceCallOverlay::wavePaintEntry(Rid, RPainter *painter, float width,
                                      float height, void *userData)
{
    auto *self = static_cast<VoiceCallOverlay *>(userData);
    if (!self) {
        return;
    }
    paintVoiceWave(painter, width, height, self->m_waveState, kOverlayWaveBars);
}

void VoiceCallOverlay::stopClickedEntry(Rid, void *userData)
{
    auto *self = static_cast<VoiceCallOverlay *>(userData);
    if (self && self->m_onStop) {
        self->m_onStop();
    }
}

void VoiceCallOverlay::interruptClickedEntry(Rid, void *userData)
{
    auto *self = static_cast<VoiceCallOverlay *>(userData);
    if (self && self->m_onInterrupt) {
        self->m_onInterrupt();
    }
}

void VoiceCallOverlay::restoreClickedEntry(Rid, void *userData)
{
    auto *self = static_cast<VoiceCallOverlay *>(userData);
    if (self && self->m_onRestoreWindow) {
        self->m_onRestoreWindow();
    }
}
} // namespace zenny::gui
