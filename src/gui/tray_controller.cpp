#include "tray_controller.h"
#include "app_icon_png.h"

#include <array>
#include <cstdint>
#include <utility>

namespace zenny::gui
{
namespace
{
std::array<uint8_t, 32 * 32 * 4> makeTrayIconRgba()
{
    std::array<uint8_t, 32 * 32 * 4> pixels{};
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 32; ++x) {
            const size_t idx = static_cast<size_t>((y * 32 + x) * 4);
            // Rounded square background (#4F46E5)
            const int dx = (x < 6) ? (6 - x) : (x > 25 ? x - 25 : 0);
            const int dy = (y < 6) ? (6 - y) : (y > 25 ? y - 25 : 0);
            if (dx * dx + dy * dy > 36) {
                continue;
            }
            pixels[idx + 0] = 79;
            pixels[idx + 1] = 70;
            pixels[idx + 2] = 229;
            pixels[idx + 3] = 255;

            // Simple 3-bar audio waveform glyph in white
            const bool bar1 = (x >= 8 && x <= 10 && y >= 12 && y <= 19);
            const bool bar2 = (x >= 14 && x <= 17 && y >= 7 && y <= 24);
            const bool bar3 = (x >= 21 && x <= 23 && y >= 11 && y <= 20);
            if (bar1 || bar2 || bar3) {
                pixels[idx + 0] = 255;
                pixels[idx + 1] = 255;
                pixels[idx + 2] = 255;
                pixels[idx + 3] = 255;
            }
        }
    }
    return pixels;
}
} // namespace

TrayController::TrayController(Rid mainWindow) : m_mainWindow(mainWindow)
{
    if (!Rtray_is_supported()) {
        return;
    }

    m_tray = Rtray_create();
    if (m_tray == R_INVALID_ID) {
        return;
    }

    int iconW = 0;
    int iconH = 0;
    uint8_t *decoded =
        Rimage_decode(kAppIconPng.data(), kAppIconPng.size(), &iconW, &iconH);
    if (decoded && iconW > 0 && iconH > 0) {
        Rtray_set_icon(m_tray, decoded, iconW, iconH);
        Rpixels_free(decoded);
    }
    else {
        const auto icon = makeTrayIconRgba();
        Rtray_set_icon(m_tray, icon.data(), 32, 32);
    }
    Rtray_set_tooltip(m_tray, Rtr("app.name"));

    rebuildMenu();
    Rtray_set_clicked_callback(
        m_tray,
        [](Rid, RMouseButton, void *userData) {
            static_cast<TrayController *>(userData)->showMainWindow();
        },
        this);
}

TrayController::~TrayController()
{
    if (m_tray != R_INVALID_ID) {
        Rtray_destroy(m_tray);
        m_tray = R_INVALID_ID;
    }
    if (m_menu != R_INVALID_ID) {
        Rwidget_destroy(m_menu);
        m_menu = R_INVALID_ID;
    }
}

void TrayController::rebuildMenu()
{
    if (m_tray == R_INVALID_ID) {
        return;
    }
    if (m_menu != R_INVALID_ID) {
        Rwidget_destroy(m_menu);
        m_menu = R_INVALID_ID;
        m_showItem = R_INVALID_ID;
        m_hideItem = R_INVALID_ID;
        m_stopVoiceCallItem = R_INVALID_ID;
        m_quitItem = R_INVALID_ID;
    }

    m_menu = Rwidget_create(R_WIDGET_MENU);
    m_showItem = Rmenu_add_item(m_menu, Rtr("tray.show"));
    Rmenu_item_set_clicked_callback(
        m_showItem,
        [](Rid, void *userData) {
            static_cast<TrayController *>(userData)->showMainWindow();
        },
        this);

    m_hideItem = Rmenu_add_item(m_menu, Rtr("tray.hide"));
    Rmenu_item_set_clicked_callback(
        m_hideItem,
        [](Rid, void *userData) {
            static_cast<TrayController *>(userData)->hideMainWindow();
        },
        this);

    if (m_voiceCallActive) {
        Rmenu_add_separator(m_menu);
        m_stopVoiceCallItem =
            Rmenu_add_item(m_menu, Rtr("tray.stop_voice_call"));
        Rmenu_item_set_clicked_callback(
            m_stopVoiceCallItem,
            [](Rid, void *userData) {
                auto *self = static_cast<TrayController *>(userData);
                if (self && self->m_onStopVoiceCall) {
                    self->m_onStopVoiceCall();
                }
            },
            this);
    }

    Rmenu_add_separator(m_menu);

    m_quitItem = Rmenu_add_item(m_menu, Rtr("tray.quit"));
    Rmenu_item_set_clicked_callback(
        m_quitItem, [](Rid, void *) { Rquit(0); }, nullptr);

    Rtray_set_menu(m_tray, m_menu);
}

void TrayController::setVisibilityCallbacks(std::function<void()> onShow,
                                            std::function<void()> onHide)
{
    m_onShow = std::move(onShow);
    m_onHide = std::move(onHide);
}

void TrayController::setStopVoiceCallCallback(
    std::function<void()> onStopVoiceCall)
{
    m_onStopVoiceCall = std::move(onStopVoiceCall);
}

void TrayController::setVoiceCallActive(bool active)
{
    if (m_voiceCallActive == active) {
        return;
    }
    m_voiceCallActive = active;
    rebuildMenu();
}

void TrayController::showMainWindow()
{
    if (m_mainWindow != R_INVALID_ID) {
        Rwindow_focus(m_mainWindow);
    }
    if (m_onShow) {
        m_onShow();
    }
}

void TrayController::hideMainWindow()
{
    if (m_mainWindow != R_INVALID_ID) {
        Rwindow_hide(m_mainWindow);
    }
    if (m_onHide) {
        m_onHide();
    }
}

void TrayController::refreshLocale()
{
    if (m_tray != R_INVALID_ID) {
        Rtray_set_tooltip(m_tray, Rtr("app.name"));
    }
    if (m_showItem != R_INVALID_ID) {
        Rmenu_item_set_text(m_showItem, Rtr("tray.show"));
    }
    if (m_hideItem != R_INVALID_ID) {
        Rmenu_item_set_text(m_hideItem, Rtr("tray.hide"));
    }
    if (m_stopVoiceCallItem != R_INVALID_ID) {
        Rmenu_item_set_text(m_stopVoiceCallItem, Rtr("tray.stop_voice_call"));
    }
    if (m_quitItem != R_INVALID_ID) {
        Rmenu_item_set_text(m_quitItem, Rtr("tray.quit"));
    }
}
} // namespace zenny::gui
