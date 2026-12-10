#pragma once

#include <Raven.h>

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

    void showMainWindow();
    void hideMainWindow();
    void refreshLocale();

private:
    Rid m_mainWindow = R_INVALID_ID;
    Rid m_tray = R_INVALID_ID;
    Rid m_menu = R_INVALID_ID;
    Rid m_showItem = R_INVALID_ID;
    Rid m_hideItem = R_INVALID_ID;
    Rid m_quitItem = R_INVALID_ID;
};
} // namespace zenny::gui
