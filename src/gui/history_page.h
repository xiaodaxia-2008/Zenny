#pragma once

#include "../core/recognition_history.h"

#include <Raven.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace zenny::gui
{
class HistoryPage final
{
public:
    HistoryPage(std::filesystem::path historyPath);
    ~HistoryPage();

    HistoryPage(const HistoryPage &) = delete;
    HistoryPage &operator=(const HistoryPage &) = delete;

    Rid rootWidget() const
    {
        return m_root;
    }

    void reload();
    void refreshTheme();

private:
    struct ItemContext
    {
        HistoryPage *page = nullptr;
        int id = 0;
        std::string text;
    };

    void buildUi();
    void renderEntries(const std::vector<core::HistoryEntry> &entries);
    void deleteEntry(int id);
    void clearAll();

    std::filesystem::path m_historyPath;
    std::unique_ptr<core::RecognitionHistory> m_history;

    Rid m_root = R_INVALID_ID;
    Rid m_headerBorder = R_INVALID_ID;
    Rid m_countLabel = R_INVALID_ID;
    Rid m_searchInput = R_INVALID_ID;
    Rid m_scrollBox = R_INVALID_ID;
    Rid m_listBox = R_INVALID_ID;

    std::vector<std::unique_ptr<ItemContext>> m_itemContexts;
};
} // namespace zenny::gui
