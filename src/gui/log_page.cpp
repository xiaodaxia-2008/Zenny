#include "log_page.h"
#include "theme_manager.h"
#include "xml_loader.h"

#include <utility>

namespace zenny::gui
{
LogPage::LogPage(std::shared_ptr<LogCapture> logCapture)
    : m_logCapture(std::move(logCapture))
{
    buildFromXml();
    updateContent();
}

LogPage::~LogPage()
{
    Raction_unbind("log.copy");
    Raction_unbind("log.clear");
}

void LogPage::buildFromXml()
{
    m_root = loadXmlWidget("ui/log_page.xml");
    if (m_root == R_INVALID_ID) {
        m_root = Rwidget_create(R_WIDGET_VBOX);
        return;
    }

    m_headerBorder = Rwidget_find(m_root, "logHeaderBorder");
    m_pathLabel = Rwidget_find(m_root, "logPathLabel");
    m_editor = Rwidget_find(m_root, "logEditor");

    styleThemeCard(m_headerBorder);

    if (m_pathLabel != R_INVALID_ID && m_logCapture) {
        Rlabel_set_text(m_pathLabel, m_logCapture->logPath().string().c_str());
        styleMutedLabel(m_pathLabel);
    }

    Raction_bind(
        "log.copy",
        [](Rid, const char *, void *userData) {
            static_cast<LogPage *>(userData)->copyAll();
        },
        this);
    Raction_bind(
        "log.clear",
        [](Rid, const char *, void *userData) {
            static_cast<LogPage *>(userData)->clearView();
        },
        this);
}

void LogPage::updateContent()
{
    if (m_editor == R_INVALID_ID || !m_logCapture) {
        return;
    }
    const std::string text = m_logCapture->snapshotText();
    Rtext_editor_set_text(m_editor, text.c_str());
    const int lines = Rtext_editor_get_line_count(m_editor);
    if (lines > 0) {
        Rtext_editor_scroll_to_line(m_editor, lines - 1);
    }
}

void LogPage::refreshIfDirty()
{
    if (m_logCapture && m_logCapture->consumeDirty()) {
        updateContent();
    }
}

void LogPage::refreshTheme()
{
    styleThemeCard(m_headerBorder);
    styleMutedLabel(m_pathLabel);
}

void LogPage::copyAll()
{
    if (!m_logCapture) {
        return;
    }
    const std::string text = m_logCapture->snapshotText();
    Rclipboard_set_text(text.c_str());
}

void LogPage::clearView()
{
    if (!m_logCapture) {
        return;
    }
    m_logCapture->clearBuffer();
    updateContent();
}
} // namespace zenny::gui
