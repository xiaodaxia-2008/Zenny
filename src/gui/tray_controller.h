#pragma once

#include <Raven.h>

#include <functional>

namespace zenny::gui
{
class TrayController final
{
public:
    explicit TrayController(Rid mainWindow);
    ~TrayController();

    TrayController(const TrayController &) = delete;
    TrayController &operator=(const TrayController &) = delete;

    bool isSupported() const
    {
        return m_tray != R_INVALID_ID;
    }

    void setVisibilityCallbacks(std::function<void()> onShow,
                                std::function<void()> onHide);
    void setStopVoiceCallCallback(std::function<void()> onStopVoiceCall);
    void setVoiceCallActive(bool active);
    void showMainWindow();
    void hideMainWindow();
    void refreshLocale();

private:
    void rebuildMenu();

    Rid m_mainWindow = R_INVALID_ID;
    Rid m_tray = R_INVALID_ID;
    Rid m_menu = R_INVALID_ID;
    Rid m_showItem = R_INVALID_ID;
    Rid m_hideItem = R_INVALID_ID;
    Rid m_stopVoiceCallItem = R_INVALID_ID;
    Rid m_quitItem = R_INVALID_ID;
    bool m_voiceCallActive = false;
    std::function<void()> m_onShow;
    std::function<void()> m_onHide;
    std::function<void()> m_onStopVoiceCall;
};
} // namespace zenny::gui
