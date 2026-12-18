#include "tools_page.h"
#include "theme_manager.h"
#include "xml_loader.h"

#include <utility>

namespace zenny::gui
{
ToolsPage::ToolsPage(std::function<void()> onOpenVideoEditor)
    : m_onOpenVideoEditor(std::move(onOpenVideoEditor))
{
    buildUi();
}

ToolsPage::~ToolsPage()
{
    Raction_unbind("tools.video_editor");
}

void ToolsPage::buildUi()
{
    m_root = loadXmlWidget("ui/tools_page.xml");
    if (m_root == R_INVALID_ID) {
        m_root = Rwidget_create(R_WIDGET_VBOX);
        return;
    }
    m_headerBorder = Rwidget_find(m_root, "toolsHeaderBorder");
    m_subtitleLabel = Rwidget_find(m_root, "toolsSubtitleLabel");
    m_videoEditorCardBorder = Rwidget_find(m_root, "toolVideoEditorCardBorder");
    m_videoEditorCard = Rwidget_find(m_root, "toolVideoEditorCard");
    refreshTheme();
    Raction_bind(
        "tools.video_editor",
        [](Rid, const char *, void *userData) {
            auto *self = static_cast<ToolsPage *>(userData);
            if (self->m_onOpenVideoEditor) {
                self->m_onOpenVideoEditor();
            }
        },
        this);
}

void ToolsPage::refreshTheme()
{
    styleThemeCard(m_headerBorder);
    styleThemeCard(m_videoEditorCardBorder);
    styleMutedLabel(m_subtitleLabel);
}
} // namespace zenny::gui
