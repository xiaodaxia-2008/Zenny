#include "history_page.h"
#include "theme_manager.h"
#include "xml_loader.h"

#include <chrono>
#include <format>
#include <sstream>
#include <utility>

namespace zenny::gui
{
namespace
{
constexpr int kMaxHistoryEntries = 100;

std::string formatLocalTime(const std::string &isoUtc)
{
    std::istringstream iss(isoUtc);
    std::chrono::sys_seconds tp;
    if (iss >> std::chrono::parse("%Y-%m-%dT%H:%M:%S", tp)) {
        const auto local =
            std::chrono::zoned_time{std::chrono::current_zone(), tp};
        return std::format("{:%Y-%m-%d %H:%M:%S}", local);
    }
    return isoUtc;
}

Rid makeIconButton(const char *iconName, const char *tooltip)
{
    Rid btn = Rwidget_create(R_WIDGET_BUTTON);
    Rbutton_set_style(btn, R_BUTTON_FLAT);
    Rwidget_set_tooltip(btn, tooltip);
    Rid img = Rwidget_create(R_WIDGET_IMAGE);
    Rimage_set_texture(img, Ricon_get(iconName));
    Rimage_set_tint_text(img, R_TRUE);
    Rwidget_set_size(img, 15.0f, 15.0f);
    Rwidget_add_child(btn, img);
    return btn;
}
} // namespace

HistoryPage::HistoryPage(std::filesystem::path historyPath)
    : m_historyPath(std::move(historyPath))
{
    buildUi();
    reload();
}

HistoryPage::~HistoryPage()
{
    Raction_unbind("history.reload");
    Raction_unbind("history.clear");
}

void HistoryPage::refreshTheme()
{
    styleThemeCard(m_headerBorder);
    styleMutedLabel(m_countLabel);
}

void HistoryPage::buildUi()
{
    m_root = loadXmlWidget("ui/history_page.xml");
    if (m_root == R_INVALID_ID) {
        m_root = Rwidget_create(R_WIDGET_VBOX);
        return;
    }

    m_headerBorder = Rwidget_find(m_root, "historyHeaderBorder");
    m_countLabel = Rwidget_find(m_root, "historyCountLabel");
    m_searchInput = Rwidget_find(m_root, "historySearchInput");
    m_scrollBox = Rwidget_find(m_root, "historyScroll");
    m_listBox = Rwidget_find(m_root, "historyListBox");

    styleThemeCard(m_headerBorder);
    styleMutedLabel(m_countLabel);

    Raction_bind(
        "history.reload",
        [](Rid, const char *, void *userData) {
            static_cast<HistoryPage *>(userData)->reload();
        },
        this);
    Raction_bind(
        "history.clear",
        [](Rid, const char *, void *userData) {
            static_cast<HistoryPage *>(userData)->clearAll();
        },
        this);
}

void HistoryPage::reload()
{
    if (!m_history) {
        auto opened = core::RecognitionHistory::open(m_historyPath);
        if (!opened) {
            const char *err = opened.error().c_str();
            Rlabel_set_text(m_countLabel,
                            Rtr_format("history.error.open", &err, 1));
            renderEntries({});
            return;
        }
        m_history = std::move(*opened);
    }

    const char *rawQuery = Rtext_input_get_text(m_searchInput);
    const std::string query = rawQuery ? rawQuery : "";
    auto result = query.empty()
                      ? m_history->entries(0, kMaxHistoryEntries)
                      : m_history->search(query, 0, kMaxHistoryEntries);
    if (!result) {
        const char *err = result.error().c_str();
        Rlabel_set_text(m_countLabel,
                        Rtr_format("history.error.read", &err, 1));
        renderEntries({});
        return;
    }

    const std::string countStr = std::to_string(result->size());
    const char *countArg = countStr.c_str();
    Rlabel_set_text(m_countLabel, Rtr_format("history.count", &countArg, 1));
    renderEntries(*result);
}

void HistoryPage::renderEntries(const std::vector<core::HistoryEntry> &entries)
{
    while (Rwidget_get_child_count(m_listBox) > 0) {
        Rwidget_destroy(Rwidget_get_child(m_listBox, 0));
    }
    m_itemContexts.clear();

    if (entries.empty()) {
        Rid emptyLabel = Rlabel_create(Rtr("history.empty"));
        styleMutedLabel(emptyLabel);
        Rslot_set_padding(emptyLabel, 4.0f, 12.0f, 4.0f, 12.0f);
        Rwidget_add_child(m_listBox, emptyLabel);
        return;
    }

    for (const auto &entry : entries) {
        auto ctx = std::make_unique<ItemContext>();
        ctx->page = this;
        ctx->id = entry.id;
        ctx->text = entry.text;
        ItemContext *rawCtx = ctx.get();
        m_itemContexts.push_back(std::move(ctx));

        Rid card = Rwidget_create(R_WIDGET_BORDER);
        Rborder_set_padding(card, 14.0f, 10.0f, 14.0f, 10.0f);
        Rborder_set_corner_radius(card, 10.0f, 10.0f, 10.0f, 10.0f);
        styleThemeCard(card);

        Rid cardBox = Rwidget_create(R_WIDGET_VBOX);
        Rpanel_set_spacing(cardBox, 6.0f);

        Rid topRow = Rwidget_create(R_WIDGET_HBOX);
        Rpanel_set_spacing(topRow, 8.0f);

        const std::string displayTime = formatLocalTime(entry.createdAt);
        Rid timeLabel = Rlabel_create(displayTime.c_str());
        Rlabel_set_text_size(timeLabel, 11.0f);
        styleMutedLabel(timeLabel);
        Rslot_set_valign(timeLabel, R_VALIGN_CENTER);
        Rwidget_add_child(topRow, timeLabel);

        Rid rowSpacer = Rwidget_create(R_WIDGET_SPACER);
        Rwidget_add_child(topRow, rowSpacer);
        Rslot_set_fill(rowSpacer, 1.0f);

        Rid copyBtn = makeIconButton("copy", Rtr("history.copy"));
        Rbutton_set_clicked_callback(
            copyBtn,
            [](Rid, void *userData) {
                const auto *item = static_cast<ItemContext *>(userData);
                Rclipboard_set_text(item->text.c_str());
            },
            rawCtx);
        Rwidget_add_child(topRow, copyBtn);

        Rid delBtn = makeIconButton("delete", Rtr("history.delete"));
        Rbutton_set_clicked_callback(
            delBtn,
            [](Rid, void *userData) {
                auto *item = static_cast<ItemContext *>(userData);
                item->page->deleteEntry(item->id);
            },
            rawCtx);
        Rwidget_add_child(topRow, delBtn);

        Rwidget_add_child(cardBox, topRow);

        Rid textLabel = Rlabel_create(entry.text.c_str());
        Rlabel_set_wrap(textLabel, R_TRUE);
        Rwidget_add_child(cardBox, textLabel);

        Rwidget_add_child(card, cardBox);
        Rwidget_add_child(m_listBox, card);
    }
}

void HistoryPage::deleteEntry(int id)
{
    if (!m_history) {
        return;
    }
    if (auto res = m_history->remove(id); !res) {
        const char *err = res.error().c_str();
        Rlabel_set_text(m_countLabel,
                        Rtr_format("history.error.delete", &err, 1));
        return;
    }
    reload();
}

void HistoryPage::clearAll()
{
    if (!m_history) {
        return;
    }
    if (auto res = m_history->clear(); !res) {
        const char *err = res.error().c_str();
        Rlabel_set_text(m_countLabel,
                        Rtr_format("history.error.clear", &err, 1));
        return;
    }
    reload();
}
} // namespace zenny::gui
