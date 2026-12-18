#pragma once

#include "../core/config_store.h"

#include <Raven.h>

#include <functional>
#include <memory>

namespace zenny::gui
{
class ToolsPage final
{
public:
    explicit ToolsPage(std::function<void()> onOpenVideoEditor);
    ~ToolsPage();

    ToolsPage(const ToolsPage &) = delete;
    ToolsPage &operator=(const ToolsPage &) = delete;

    Rid rootWidget() const
    {
        return m_root;
    }

    void refreshTheme();

private:
    void buildUi();

    std::function<void()> m_onOpenVideoEditor;
    Rid m_root = R_INVALID_ID;
    Rid m_headerBorder = R_INVALID_ID;
    Rid m_subtitleLabel = R_INVALID_ID;
    Rid m_videoEditorCardBorder = R_INVALID_ID;
    Rid m_videoEditorCard = R_INVALID_ID;
};
} // namespace zenny::gui
