#pragma once

#include "log_capture.h"

#include <Raven.h>

#include <memory>

namespace zenny::gui
{
class LogPage final
{
public:
    LogPage(std::shared_ptr<LogCapture> logCapture);
    ~LogPage();

    LogPage(const LogPage &) = delete;
    LogPage &operator=(const LogPage &) = delete;

    Rid rootWidget() const
    {
        return m_root;
    }

    void refreshIfDirty();
    void refreshTheme();

private:
    void buildFromXml();
    void updateContent();
    void copyAll();
    void clearView();

    std::shared_ptr<LogCapture> m_logCapture;
    Rid m_root = R_INVALID_ID;
    Rid m_headerBorder = R_INVALID_ID;
    Rid m_pathLabel = R_INVALID_ID;
    Rid m_editor = R_INVALID_ID;
};
} // namespace zenny::gui
