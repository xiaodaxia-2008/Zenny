#include "chat_page.h"
#include "clipboard.h"
#include "theme_manager.h"
#include "xml_loader.h"

#include "../core/http_client.h"
#include "../core/recognition_history.h"
#include "../core/voice_chat_client.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <memory>
#include <utility>

namespace zenny::gui
{
namespace
{
constexpr float kBubbleCornerRadius = 10.0f;
constexpr float kTabCornerRadius = 8.0f;
constexpr float kHistoryPopupWidth = 340.0f;
constexpr std::size_t kContextCapacityBytes = 200000;
constexpr std::size_t kMaxTabLabelCodepoints = 14;

constexpr std::array<const char *, 4> kReasoningIds = {"default", "low",
                                                       "medium", "high"};
constexpr std::array<const char *, 4> kReasoningLabelKeys = {
    "chat.reasoning.default", "chat.reasoning.low", "chat.reasoning.medium",
    "chat.reasoning.high"};

constexpr const char *kVoiceCallStartTurnHint =
    "[系统提示：已开启双向语音对话模式。"
    "你的回复会直接通过语音合成（TTS）朗读给用户听。"
    "请务必简短、口语化、自然直接（通常 1 到 3 句话），"
    "严禁输出任何 Markdown 格式（不要使用 # 标题、**加粗**、列表符号、"
    "代码块、表格或引用），仅输出纯文本。]\n\n";
constexpr const char *kVoiceCallEndTurnHint =
    "[系统提示：双向语音对话模式已结束。"
    "已恢复普通文字对话模式，请按照正常格式进行输出"
    "（可正常使用 Markdown、标题、列表、代码块等）。]\n\n";

constexpr const char *kMicSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M12 2a3 3 0 0 0-3 3v7a3 3 0 0 0 6 0V5a3 3 0 0 0-3-3Z"/><path d="M19 10v2a7 7 0 0 1-14 0v-2"/><line x1="12" x2="12" y1="19" y2="22"/></svg>)";
constexpr const char *kStopSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="currentColor" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><rect x="7" y="7" width="10" height="10" rx="2"/></svg>)";
constexpr const char *kSendSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.5" stroke-linecap="round" stroke-linejoin="round"><path d="M12 19V5"/><path d="m5 12 7-7 7 7"/></svg>)";
constexpr const char *kArrowDownSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round"><path d="M12 5v14"/><path d="m19 12-7 7-7-7"/></svg>)";
constexpr const char *kBusySvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="currentColor"><circle cx="5" cy="12" r="2"/><circle cx="12" cy="12" r="2"/><circle cx="19" cy="12" r="2"/></svg>)";
constexpr const char *kCallSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M22 16.92v3a2 2 0 0 1-2.18 2 19.79 19.79 0 0 1-8.63-3.07 19.5 19.5 0 0 1-6-6 19.79 19.79 0 0 1-3.07-8.67A2 2 0 0 1 4.11 2h3a2 2 0 0 1 2 1.72c.127.96.361 1.903.7 2.81a2 2 0 0 1-.45 2.11L8.09 9.91a16 16 0 0 0 6 6l1.27-1.27a2 2 0 0 1 2.11-.45c.907.339 1.85.573 2.81.7A2 2 0 0 1 22 16.92Z"/></svg>)";
constexpr const char *kHangupSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.2" stroke-linecap="round" stroke-linejoin="round"><path d="M10.68 13.31a16 16 0 0 0 3.41 2.6l1.27-1.27a2 2 0 0 1 2.11-.45c.907.339 1.85.573 2.81.7A2 2 0 0 1 22 16.92v3a2 2 0 0 1-2.18 2 19.79 19.79 0 0 1-8.63-3.07 19.42 19.42 0 0 1-3.33-2.67"/><path d="M6.22 10.68A19.42 19.42 0 0 1 3.07 5.5 2 2 0 0 1 4.11 2h3a2 2 0 0 1 2 1.72c.127.96.361 1.903.7 2.81a2 2 0 0 1-.45 2.11L8.09 9.91"/><line x1="2" x2="22" y1="2" y2="22"/></svg>)";

Rid createSvgTexture(const char *svg)
{
    return Rtexture_create_from_svg(svg, std::strlen(svg), 0.0f);
}

Rid makeIconButton(const char *iconName, const char *tooltip, float iconSize,
                   float buttonSize)
{
    Rid btn = Rwidget_create(R_WIDGET_BUTTON);
    Rbutton_set_style(btn, R_BUTTON_FLAT);
    Rwidget_set_tooltip(btn, tooltip);
    Rwidget_set_size(btn, buttonSize, buttonSize);
    const float pad = std::max(0.0f, (buttonSize - iconSize) * 0.5f);
    Rwidget_set_metric(btn, R_METRIC_PADDING_X, pad);
    Rwidget_set_metric(btn, R_METRIC_PADDING_Y, pad);
    Rwidget_set_metric(btn, R_METRIC_CORNER_RADIUS, 6.0f);
    Rid img = Rwidget_create(R_WIDGET_IMAGE);
    Rimage_set_texture(img, Ricon_get(iconName));
    Rimage_set_tint_text(img, R_TRUE);
    Rwidget_set_size(img, iconSize, iconSize);
    Rwidget_add_child(btn, img);
    return btn;
}

std::string truncateUtf8(const std::string &text, std::size_t maxCodepoints)
{
    std::size_t count = 0;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto byte = static_cast<unsigned char>(text[pos]);
        std::size_t len = 1;
        if ((byte & 0xE0) == 0xC0) {
            len = 2;
        }
        else if ((byte & 0xF0) == 0xE0) {
            len = 3;
        }
        else if ((byte & 0xF8) == 0xF0) {
            len = 4;
        }
        if (pos + len > text.size()) {
            break;
        }
        if (count >= maxCodepoints) {
            return text.substr(0, pos) + "…";
        }
        pos += len;
        ++count;
    }
    return text;
}

std::string formatUnixLocalTime(std::int64_t seconds)
{
    if (seconds <= 0) {
        return {};
    }
    try {
        const auto tp = std::chrono::sys_seconds{std::chrono::seconds{seconds}};
        const auto local =
            std::chrono::zoned_time{std::chrono::current_zone(), tp};
        return std::format("{:%m-%d %H:%M}", local);
    }
    catch (...) {
        return {};
    }
}

std::string joinOutlineLines(const std::vector<std::string> &steps)
{
    std::string out;
    for (std::size_t i = 0; i < steps.size(); ++i) {
        if (i > 0) {
            out += '\n';
        }
        out += steps[i];
    }
    return out;
}

void clearChildren(Rid widget)
{
    if (widget == R_INVALID_ID) {
        return;
    }
    while (Rwidget_get_child_count(widget) > 0) {
        Rwidget_destroy(Rwidget_get_child(widget, 0));
    }
}

std::string firstUserMessagePreview(const core::ChatSessionRecord &record)
{
    for (const auto &msg : record.messages) {
        if (msg.role == "user" && !msg.content.empty()) {
            std::string singleLine;
            for (const char ch : msg.content) {
                if (ch == '\r' || ch == '\n') {
                    singleLine.push_back(' ');
                }
                else {
                    singleLine.push_back(ch);
                }
            }
            return truncateUtf8(singleLine, 24);
        }
    }
    return {};
}
} // namespace

ChatPage::ChatPage(std::shared_ptr<core::ConfigStore> configStore,
                   std::filesystem::path historyPath,
                   std::function<void()> onConfigUpdated, Rid window,
                   std::shared_ptr<core::ServiceChatVoiceContext> voiceContext)
    : m_configStore(std::move(configStore)),
      m_historyPath(std::move(historyPath)),
      m_sessionsPath(m_historyPath.parent_path() / "chat_sessions.json"),
      m_onConfigUpdated(std::move(onConfigUpdated)),
      m_voiceContext(std::move(voiceContext)),
      m_alive(std::make_shared<std::atomic_bool>(true)), m_window(window)
{
    m_api = std::make_unique<core::ApplicationApi>(
        [store = m_configStore] {
            return store ? store->state() : nlohmann::json::object();
        },
        [store =
             m_configStore](const nlohmann::json &patch) -> core::ApiResult {
            if (!store) {
                return std::unexpected("config store unavailable");
            }
            std::string message;
            if (!store->applyPatch(patch, message)) {
                return std::unexpected(message);
            }
            return core::ApiResponse{message, store->state()};
        },
        [store = m_configStore]() -> core::ApiResult {
            if (!store) {
                return std::unexpected("config store unavailable");
            }
            std::string message;
            if (!store->reset(message)) {
                return std::unexpected(message);
            }
            return core::ApiResponse{message, store->state()};
        },
        [path = m_historyPath](const nlohmann::json &args) -> core::ApiResult {
            const auto query = args.is_object()
                                   ? args.value("query", std::string{})
                                   : std::string{};
            const int offset = args.is_object() ? args.value("offset", 0) : 0;
            const int limit = args.is_object() ? args.value("limit", 50) : 50;
            if (offset < 0 || limit < 1 || limit > 200) {
                return std::unexpected(
                    "offset must be >= 0 and limit must be 1..200");
            }
            auto history = core::RecognitionHistory::open(path);
            if (!history) {
                return std::unexpected(history.error());
            }
            auto entries = (*history)->search(query, offset, limit);
            if (!entries) {
                return std::unexpected(entries.error());
            }
            auto rows = nlohmann::json::array();
            for (const auto &entry : *entries) {
                rows.push_back({{"id", entry.id},
                                {"text", entry.text},
                                {"createdAt", entry.createdAt}});
            }
            const auto count = rows.size();
            return core::ApiResponse{
                "Recognition history entries",
                {{"entries", std::move(rows)}, {"count", count}}};
        });

    loadSessionsOnStartup();
    buildUi();
    refreshModelStatus();
    rebuildTabBar();
    renderActiveTabMessages();
    updateAttachmentBar();
    updateContextIndicator();
    updateVoiceButton();
    setBusy(activeTab().busy);
}

void ChatPage::deferredActionEntry(void *data)
{
    std::unique_ptr<DeferredActionTask> task(
        static_cast<DeferredActionTask *>(data));
    if (!task || !task->alive || !task->alive->load() || !task->page) {
        return;
    }
    auto *page = task->page;
    switch (task->kind) {
    case DeferredActionKind::SwitchTab:
        page->switchToTab(task->sessionId);
        break;
    case DeferredActionKind::CloseTab:
        page->closeTab(task->sessionId);
        break;
    case DeferredActionKind::OpenHistorySession:
        if (page->m_historyPopup != R_INVALID_ID &&
            Rpopup_is_open(page->m_historyPopup))
        {
            Rpopup_close(page->m_historyPopup, 1);
        }
        page->openOrFocusSession(task->sessionId);
        break;
    case DeferredActionKind::DeleteHistorySession:
        page->deleteSavedSession(task->sessionId);
        break;
    case DeferredActionKind::CopyMessage:
        page->copyMessageText(task->sessionId, task->messageIndex);
        break;
    case DeferredActionKind::RetryMessage:
        page->retryFromMessage(task->sessionId, task->messageIndex);
        break;
    }
}

void ChatPage::buttonActionCallback(Rid, void *userData)
{
    auto *payload = static_cast<ButtonActionPayload *>(userData);
    if (!payload || !payload->page) {
        return;
    }
    auto *task = new DeferredActionTask{payload->page, payload->page->m_alive,
                                        payload->kind, payload->sessionId,
                                        payload->messageIndex};
    Rtask_post(&ChatPage::deferredActionEntry, task);
}

void ChatPage::menuItemActionCallback(Rid item, void *userData)
{
    buttonActionCallback(item, userData);
}

int ChatPage::userBubbleEventEntry(Rid, const REvent *event, void *userData)
{
    if (!event || event->type != R_EVENT_MOUSE_DOWN ||
        event->button != R_MOUSE_RIGHT)
    {
        return R_FALSE;
    }
    auto *payload = static_cast<MessageContextPayload *>(userData);
    if (!payload || !payload->page) {
        return R_FALSE;
    }
    payload->page->showUserMessageMenu(payload->tabId, payload->messageIndex,
                                       event->x, event->y);
    return R_TRUE;
}

void ChatPage::loadSessionsOnStartup()
{
    auto snapshot = core::loadChatSessions(m_sessionsPath);
    m_savedSessions = std::move(snapshot.sessions);
    m_tabs.clear();

    for (const auto &openId : snapshot.openSessionIds) {
        if (auto *saved = findSavedSession(openId)) {
            ChatTab tab;
            tab.id = saved->id;
            tab.title = saved->title;
            tab.createdAt = saved->createdAt;
            tab.updatedAt = saved->updatedAt;
            tab.inputTokens = saved->inputTokens;
            tab.outputTokens = saved->outputTokens;
            tab.cachedTokens = saved->cachedTokens;
            tab.titleRequested = !saved->messages.empty();
            for (const auto &msg : saved->messages) {
                tab.messages.push_back(RuntimeMessage{msg.role,
                                                      msg.content,
                                                      msg.isError,
                                                      msg.outline,
                                                      msg.toolCount,
                                                      {},
                                                      msg.modelPrefix});
            }
            m_tabs.push_back(std::move(tab));
        }
    }

    if (m_tabs.empty()) {
        ChatTab tab;
        tab.id = core::generateChatSessionId();
        const auto now = core::currentUnixSeconds();
        tab.createdAt = now;
        tab.updatedAt = now;
        m_tabs.push_back(std::move(tab));
        m_activeTabIndex = 0;
        return;
    }

    m_activeTabIndex = 0;
    if (!snapshot.activeSessionId.empty()) {
        for (std::size_t i = 0; i < m_tabs.size(); ++i) {
            if (m_tabs[i].id == snapshot.activeSessionId) {
                m_activeTabIndex = i;
                break;
            }
        }
    }
}

void ChatPage::syncTabToSavedSessions(const ChatTab &tab)
{
    if (tab.messages.empty()) {
        return;
    }
    core::ChatSessionRecord record;
    record.id = tab.id;
    record.title = tab.title;
    record.createdAt = tab.createdAt;
    record.updatedAt = tab.updatedAt;
    record.inputTokens = tab.inputTokens;
    record.outputTokens = tab.outputTokens;
    record.cachedTokens = tab.cachedTokens;
    for (const auto &msg : tab.messages) {
        record.messages.push_back(core::ChatStoredMessage{
            msg.role, msg.content, msg.isError, msg.outline, msg.toolCount,
            msg.modelPrefix});
    }
    if (auto *existing = findSavedSession(tab.id)) {
        *existing = std::move(record);
    }
    else {
        m_savedSessions.push_back(std::move(record));
    }
}

void ChatPage::saveSessions()
{
    for (const auto &tab : m_tabs) {
        syncTabToSavedSessions(tab);
    }
    core::ChatSessionsSnapshot snapshot;
    snapshot.sessions = m_savedSessions;
    for (const auto &tab : m_tabs) {
        if (!tab.messages.empty()) {
            snapshot.openSessionIds.push_back(tab.id);
        }
    }
    if (m_activeTabIndex < m_tabs.size() &&
        !m_tabs[m_activeTabIndex].messages.empty())
    {
        snapshot.activeSessionId = m_tabs[m_activeTabIndex].id;
    }
    std::string error;
    if (!core::saveChatSessions(m_sessionsPath, snapshot, error)) {
        spdlog::warn("[chat] Failed to save chat sessions: {}", error);
    }
}

ChatPage::ChatTab &ChatPage::activeTab()
{
    if (m_tabs.empty()) {
        ChatTab tab;
        tab.id = core::generateChatSessionId();
        const auto now = core::currentUnixSeconds();
        tab.createdAt = now;
        tab.updatedAt = now;
        m_tabs.push_back(std::move(tab));
        m_activeTabIndex = 0;
    }
    if (m_activeTabIndex >= m_tabs.size()) {
        m_activeTabIndex = m_tabs.size() - 1;
    }
    return m_tabs[m_activeTabIndex];
}

const ChatPage::ChatTab &ChatPage::activeTab() const
{
    return m_tabs[std::min(m_activeTabIndex, m_tabs.size() - 1)];
}

ChatPage::ChatTab *ChatPage::findOpenTab(const std::string &id)
{
    for (auto &tab : m_tabs) {
        if (tab.id == id) {
            return &tab;
        }
    }
    return nullptr;
}

core::ChatSessionRecord *ChatPage::findSavedSession(const std::string &id)
{
    for (auto &record : m_savedSessions) {
        if (record.id == id) {
            return &record;
        }
    }
    return nullptr;
}

void ChatPage::createNewTab()
{
    if (m_input != R_INVALID_ID) {
        const char *draft = Rtext_editor_get_text(m_input);
        activeTab().draftText = draft ? draft : "";
    }
    ChatTab tab;
    tab.id = core::generateChatSessionId();
    const auto now = core::currentUnixSeconds();
    tab.createdAt = now;
    tab.updatedAt = now;
    m_tabs.push_back(std::move(tab));
    m_activeTabIndex = m_tabs.size() - 1;
    if (m_input != R_INVALID_ID) {
        Rtext_editor_set_text(m_input, "");
    }
    rebuildTabBar();
    renderActiveTabMessages();
    updateAttachmentBar();
    updateContextIndicator();
    setBusy(false);
    saveSessions();
    if (m_input != R_INVALID_ID) {
        Rwidget_focus(m_input);
    }
}

void ChatPage::switchToTab(const std::string &id)
{
    std::size_t target = m_tabs.size();
    for (std::size_t i = 0; i < m_tabs.size(); ++i) {
        if (m_tabs[i].id == id) {
            target = i;
            break;
        }
    }
    if (target >= m_tabs.size() || target == m_activeTabIndex) {
        return;
    }
    if (m_input != R_INVALID_ID) {
        const char *draft = Rtext_editor_get_text(m_input);
        activeTab().draftText = draft ? draft : "";
    }
    m_activeTabIndex = target;
    if (m_input != R_INVALID_ID) {
        Rtext_editor_set_text(m_input, activeTab().draftText.c_str());
    }
    rebuildTabBar();
    renderActiveTabMessages();
    updateAttachmentBar();
    updateContextIndicator();
    setBusy(activeTab().busy);
    saveSessions();
    if (m_input != R_INVALID_ID) {
        Rwidget_focus(m_input);
    }
}

void ChatPage::closeTab(const std::string &id)
{
    std::size_t index = m_tabs.size();
    for (std::size_t i = 0; i < m_tabs.size(); ++i) {
        if (m_tabs[i].id == id) {
            index = i;
            break;
        }
    }
    if (index >= m_tabs.size()) {
        return;
    }
    // Save current draft before closing if active.
    if (index == m_activeTabIndex && m_input != R_INVALID_ID) {
        const char *draft = Rtext_editor_get_text(m_input);
        m_tabs[index].draftText = draft ? draft : "";
    }
    // Preserve conversation in saved history before removing the tab.
    syncTabToSavedSessions(m_tabs[index]);

    m_tabs.erase(m_tabs.begin() + static_cast<std::ptrdiff_t>(index));
    if (m_tabs.empty()) {
        ChatTab tab;
        tab.id = core::generateChatSessionId();
        const auto now = core::currentUnixSeconds();
        tab.createdAt = now;
        tab.updatedAt = now;
        m_tabs.push_back(std::move(tab));
        m_activeTabIndex = 0;
    }
    else if (index < m_activeTabIndex) {
        --m_activeTabIndex;
    }
    else if (m_activeTabIndex >= m_tabs.size()) {
        m_activeTabIndex = m_tabs.size() - 1;
    }

    if (m_input != R_INVALID_ID) {
        Rtext_editor_set_text(m_input, activeTab().draftText.c_str());
    }
    rebuildTabBar();
    renderActiveTabMessages();
    updateAttachmentBar();
    updateContextIndicator();
    setBusy(activeTab().busy);
    saveSessions();
    if (m_input != R_INVALID_ID) {
        Rwidget_focus(m_input);
    }
}

void ChatPage::openOrFocusSession(const std::string &id)
{
    if (findOpenTab(id)) {
        switchToTab(id);
        return;
    }
    const auto *saved = findSavedSession(id);
    if (!saved) {
        return;
    }
    if (m_input != R_INVALID_ID) {
        const char *draft = Rtext_editor_get_text(m_input);
        activeTab().draftText = draft ? draft : "";
    }
    ChatTab tab;
    tab.id = saved->id;
    tab.title = saved->title;
    tab.createdAt = saved->createdAt;
    tab.updatedAt = saved->updatedAt;
    tab.inputTokens = saved->inputTokens;
    tab.outputTokens = saved->outputTokens;
    tab.cachedTokens = saved->cachedTokens;
    tab.titleRequested = true;
    for (const auto &msg : saved->messages) {
        tab.messages.push_back(RuntimeMessage{msg.role,
                                              msg.content,
                                              msg.isError,
                                              msg.outline,
                                              msg.toolCount,
                                              {},
                                              msg.modelPrefix});
    }
    m_tabs.push_back(std::move(tab));
    m_activeTabIndex = m_tabs.size() - 1;
    if (m_input != R_INVALID_ID) {
        Rtext_editor_set_text(m_input, "");
    }
    rebuildTabBar();
    renderActiveTabMessages();
    updateAttachmentBar();
    updateContextIndicator();
    setBusy(activeTab().busy);
    saveSessions();
    if (m_input != R_INVALID_ID) {
        Rwidget_focus(m_input);
    }
}

void ChatPage::deleteSavedSession(const std::string &id)
{
    m_savedSessions.erase(
        std::remove_if(m_savedSessions.begin(), m_savedSessions.end(),
                       [&](const core::ChatSessionRecord &record) {
                           return record.id == id;
                       }),
        m_savedSessions.end());

    // If open in a tab, remove it cleanly without re-adding to saved history.
    for (std::size_t i = 0; i < m_tabs.size(); ++i) {
        if (m_tabs[i].id == id) {
            m_tabs.erase(m_tabs.begin() + static_cast<std::ptrdiff_t>(i));
            if (m_tabs.empty()) {
                ChatTab tab;
                tab.id = core::generateChatSessionId();
                const auto now = core::currentUnixSeconds();
                tab.createdAt = now;
                tab.updatedAt = now;
                m_tabs.push_back(std::move(tab));
                m_activeTabIndex = 0;
            }
            else if (i < m_activeTabIndex) {
                --m_activeTabIndex;
            }
            else if (m_activeTabIndex >= m_tabs.size()) {
                m_activeTabIndex = m_tabs.size() - 1;
            }
            if (m_input != R_INVALID_ID) {
                Rtext_editor_set_text(m_input, activeTab().draftText.c_str());
            }
            rebuildTabBar();
            renderActiveTabMessages();
            updateAttachmentBar();
            updateContextIndicator();
            setBusy(activeTab().busy);
            break;
        }
    }

    saveSessions();
    if (m_historyPopup != R_INVALID_ID && Rpopup_is_open(m_historyPopup)) {
        rebuildHistoryPopup();
    }
}

void ChatPage::rebuildTabBar()
{
    if (m_tabsBox == R_INVALID_ID) {
        return;
    }
    clearChildren(m_tabsBox);
    m_tabActionPayloads.clear();

    float ir = 1.0f, ig = 1.0f, ib = 1.0f, ia = 1.0f;
    Rtheme_get_color(R_COLOR_INPUT, &ir, &ig, &ib, &ia);
    float br = 0.5f, bg = 0.5f, bb = 0.5f, ba = 1.0f;
    Rtheme_get_color(R_COLOR_BORDER, &br, &bg, &bb, &ba);

    for (std::size_t i = 0; i < m_tabs.size(); ++i) {
        const auto &tab = m_tabs[i];
        const bool isActive = (i == m_activeTabIndex);

        Rid pill = Rwidget_create(R_WIDGET_BORDER);
        Rborder_set_padding(pill, 6.0f, 2.0f, 4.0f, 2.0f);
        Rborder_set_corner_radius(pill, kTabCornerRadius, kTabCornerRadius,
                                  kTabCornerRadius, kTabCornerRadius);
        Rborder_set_material(pill, R_MATERIAL_SOLID);
        if (isActive) {
            Rborder_set_background(pill, ir, ig, ib, 0.96f);
            Rborder_set_outline(pill, 1.0f, br, bg, bb, ba * 0.75f);
        }
        else {
            Rborder_set_background(pill, 0.0f, 0.0f, 0.0f, 0.0f);
            Rborder_set_outline(pill, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
        }

        Rid row = Rwidget_create(R_WIDGET_HBOX);
        Rpanel_set_spacing(row, 2.0f);

        const std::string fullTitle =
            tab.title.empty() ? std::string(Rtr("chat.title")) : tab.title;
        const std::string displayTitle =
            truncateUtf8(fullTitle, kMaxTabLabelCodepoints);

        Rid titleBtn = Rbutton_create(displayTitle.c_str());
        Rbutton_set_style(titleBtn, R_BUTTON_FLAT);
        Rwidget_set_metric(titleBtn, R_METRIC_PADDING_X, 6.0f);
        Rwidget_set_metric(titleBtn, R_METRIC_PADDING_Y, 2.0f);
        Rwidget_set_metric(titleBtn, R_METRIC_CORNER_RADIUS, 6.0f);
        Rwidget_set_tooltip(titleBtn, fullTitle.c_str());
        if (!isActive) {
            float tr = 0.5f, tg = 0.5f, tb = 0.5f, ta = 1.0f;
            Rtheme_get_color(R_COLOR_TEXT, &tr, &tg, &tb, &ta);
            Rwidget_set_color(titleBtn, R_COLOR_TEXT, tr, tg, tb, ta * 0.65f);
        }
        auto switchPayload = std::make_unique<ButtonActionPayload>(
            ButtonActionPayload{this, DeferredActionKind::SwitchTab, tab.id});
        Rbutton_set_clicked_callback(titleBtn, &ChatPage::buttonActionCallback,
                                     switchPayload.get());
        m_tabActionPayloads.push_back(std::move(switchPayload));
        Rwidget_add_child(row, titleBtn);

        Rid closeBtn =
            makeIconButton("close", Rtr("chat.tab_close"), 12.0f, 22.0f);
        auto closePayload = std::make_unique<ButtonActionPayload>(
            ButtonActionPayload{this, DeferredActionKind::CloseTab, tab.id});
        Rbutton_set_clicked_callback(closeBtn, &ChatPage::buttonActionCallback,
                                     closePayload.get());
        m_tabActionPayloads.push_back(std::move(closePayload));
        Rslot_set_valign(closeBtn, R_VALIGN_CENTER);
        Rwidget_add_child(row, closeBtn);

        Rwidget_add_child(pill, row);
        Rslot_set_valign(pill, R_VALIGN_CENTER);
        Rwidget_add_child(m_tabsBox, pill);
    }
}

void ChatPage::renderActiveTabMessages()
{
    m_thinkingCard = R_INVALID_ID;
    m_thinkingOutlineLabel = R_INVALID_ID;
    m_messageContextPayloads.clear();
    clearChildren(m_messagesBox);
    const auto &tab = activeTab();
    if (tab.messages.empty()) {
        showWelcomeHint();
    }
    else {
        for (std::size_t i = 0; i < tab.messages.size(); ++i) {
            const auto &msg = tab.messages[i];
            appendMessageBubble(msg.role, msg.content, msg.isError, msg.outline,
                                msg.toolCount, i);
        }
    }
    if (tab.busy) {
        std::string outline;
        {
            std::lock_guard lock(m_replyMutex);
            if (const auto it = m_liveProgress.find(tab.id);
                it != m_liveProgress.end())
            {
                outline = joinOutlineLines(it->second.steps);
            }
        }
        appendThinkingCard(outline);
    }
    if (m_scrollBox != R_INVALID_ID) {
        Rscroll_box_scroll_to_end(m_scrollBox);
    }
}

void ChatPage::styleHistoryPopup()
{
    if (m_historyPopup == R_INVALID_ID) {
        return;
    }
    float pr = 1.0f, pg = 1.0f, pb = 1.0f, pa = 1.0f;
    Rtheme_get_color(R_COLOR_PANEL, &pr, &pg, &pb, &pa);
    float br = 0.5f, bg = 0.5f, bb = 0.5f, ba = 1.0f;
    Rtheme_get_color(R_COLOR_BORDER, &br, &bg, &bb, &ba);
    Rborder_set_material(m_historyPopup, R_MATERIAL_SOLID);
    Rborder_set_background(m_historyPopup, pr, pg, pb, 0.98f);
    Rborder_set_outline(m_historyPopup, 1.0f, br, bg, bb, ba * 0.85f);
    Rborder_set_corner_radius(m_historyPopup, 12.0f, 12.0f, 12.0f, 12.0f);
    Rborder_set_shadow(m_historyPopup, 20.0f, 0.0f, 8.0f);
}

void ChatPage::rebuildHistoryPopup()
{
    if (m_historyPopup == R_INVALID_ID) {
        m_historyPopup = Rwidget_create(R_WIDGET_BORDER);
        Rborder_set_padding(m_historyPopup, 12.0f, 12.0f, 12.0f, 12.0f);
        Rwidget_set_size(m_historyPopup, kHistoryPopupWidth, 380.0f);

        Rid box = Rwidget_create(R_WIDGET_VBOX);
        Rpanel_set_spacing(box, 8.0f);

        m_historyPopupTitle = Rlabel_create(Rtr("chat.history_title"));
        Rlabel_set_text_size(m_historyPopupTitle, 14.0f);
        Rwidget_add_child(box, m_historyPopupTitle);

        Rid sep = Rwidget_create(R_WIDGET_SEPARATOR);
        Rwidget_add_child(box, sep);

        Rid scroll = Rwidget_create(R_WIDGET_SCROLL_BOX);
        m_historyPopupList = Rwidget_create(R_WIDGET_VBOX);
        Rpanel_set_spacing(m_historyPopupList, 6.0f);
        Rwidget_add_child(scroll, m_historyPopupList);
        Rslot_set_fill(scroll, 1.0f);
        Rwidget_add_child(box, scroll);

        Rwidget_add_child(m_historyPopup, box);
    }

    styleHistoryPopup();
    if (m_historyPopupTitle != R_INVALID_ID) {
        Rlabel_set_text(m_historyPopupTitle, Rtr("chat.history_title"));
    }

    clearChildren(m_historyPopupList);
    m_historyActionPayloads.clear();

    // Sync active tab changes before showing history list.
    for (const auto &tab : m_tabs) {
        syncTabToSavedSessions(tab);
    }

    std::vector<const core::ChatSessionRecord *> sorted;
    sorted.reserve(m_savedSessions.size());
    for (const auto &record : m_savedSessions) {
        if (!record.messages.empty()) {
            sorted.push_back(&record);
        }
    }
    std::sort(
        sorted.begin(), sorted.end(),
        [](const core::ChatSessionRecord *a, const core::ChatSessionRecord *b) {
            return a->updatedAt > b->updatedAt;
        });

    if (sorted.empty()) {
        Rid emptyLabel = Rlabel_create(Rtr("chat.history_empty"));
        Rlabel_set_text_size(emptyLabel, 13.0f);
        styleMutedLabel(emptyLabel);
        Rslot_set_padding(emptyLabel, 4.0f, 16.0f, 4.0f, 16.0f);
        Rwidget_add_child(m_historyPopupList, emptyLabel);
        return;
    }

    float ir = 1.0f, ig = 1.0f, ib = 1.0f, ia = 1.0f;
    Rtheme_get_color(R_COLOR_INPUT, &ir, &ig, &ib, &ia);
    float br = 0.5f, bg = 0.5f, bb = 0.5f, ba = 1.0f;
    Rtheme_get_color(R_COLOR_BORDER, &br, &bg, &bb, &ba);

    for (const auto *record : sorted) {
        const bool isActive = (record->id == activeTab().id);
        Rid card = Rwidget_create(R_WIDGET_BORDER);
        Rborder_set_padding(card, 8.0f, 6.0f, 6.0f, 6.0f);
        Rborder_set_corner_radius(card, 8.0f, 8.0f, 8.0f, 8.0f);
        Rborder_set_material(card, R_MATERIAL_SOLID);
        if (isActive) {
            float ar = 0.2f, ag = 0.45f, ab = 0.85f, aa = 1.0f;
            Rtheme_get_color(R_COLOR_ACCENT, &ar, &ag, &ab, &aa);
            Rborder_set_background(card, ar, ag, ab, 0.14f);
            Rborder_set_outline(card, 1.0f, ar, ag, ab, 0.45f);
        }
        else {
            Rborder_set_background(card, ir, ig, ib, 0.65f);
            Rborder_set_outline(card, 1.0f, br, bg, bb, ba * 0.4f);
        }

        Rid row = Rwidget_create(R_WIDGET_HBOX);
        Rpanel_set_spacing(row, 4.0f);

        std::string title = record->title;
        if (title.empty()) {
            title = firstUserMessagePreview(*record);
        }
        if (title.empty()) {
            title = Rtr("chat.title");
        }
        const std::string displayTitle = truncateUtf8(title, 20);
        const std::string countStr = std::to_string(record->messages.size());
        const char *countArg = countStr.c_str();
        std::string meta = Rtr_format("chat.history_messages", &countArg, 1);
        if (const auto ts = formatUnixLocalTime(record->updatedAt); !ts.empty())
        {
            meta = ts + "  ·  " + meta;
        }

        Rid openBtn = Rwidget_create(R_WIDGET_BUTTON);
        Rbutton_set_style(openBtn, R_BUTTON_FLAT);
        Rwidget_set_tooltip(openBtn, title.c_str());
        Rid infoBox = Rwidget_create(R_WIDGET_VBOX);
        Rpanel_set_spacing(infoBox, 2.0f);
        Rid titleLabel = Rlabel_create(displayTitle.c_str());
        Rlabel_set_text_size(titleLabel, 13.0f);
        Rwidget_add_child(infoBox, titleLabel);
        Rid metaLabel = Rlabel_create(meta.c_str());
        Rlabel_set_text_size(metaLabel, 11.0f);
        styleMutedLabel(metaLabel);
        Rwidget_add_child(infoBox, metaLabel);
        Rslot_set_halign(infoBox, R_HALIGN_LEFT);
        Rwidget_add_child(openBtn, infoBox);

        auto openPayload =
            std::make_unique<ButtonActionPayload>(ButtonActionPayload{
                this, DeferredActionKind::OpenHistorySession, record->id});
        Rbutton_set_clicked_callback(openBtn, &ChatPage::buttonActionCallback,
                                     openPayload.get());
        m_historyActionPayloads.push_back(std::move(openPayload));
        Rslot_set_fill(openBtn, 1.0f);
        Rwidget_add_child(row, openBtn);

        Rid delBtn =
            makeIconButton("delete", Rtr("chat.history_delete"), 14.0f, 28.0f);
        auto delPayload =
            std::make_unique<ButtonActionPayload>(ButtonActionPayload{
                this, DeferredActionKind::DeleteHistorySession, record->id});
        Rbutton_set_clicked_callback(delBtn, &ChatPage::buttonActionCallback,
                                     delPayload.get());
        m_historyActionPayloads.push_back(std::move(delPayload));
        Rslot_set_valign(delBtn, R_VALIGN_CENTER);
        Rwidget_add_child(row, delBtn);

        Rwidget_add_child(card, row);
        Rslot_set_halign(card, R_HALIGN_FILL);
        Rwidget_add_child(m_historyPopupList, card);
    }
}

void ChatPage::showHistoryPopup()
{
    if (m_historyPopup != R_INVALID_ID && Rpopup_is_open(m_historyPopup)) {
        Rpopup_close(m_historyPopup, 0);
        return;
    }
    rebuildHistoryPopup();
    const Rid window =
        m_window != R_INVALID_ID ? m_window : Rwidget_get_window(m_root);
    if (window == R_INVALID_ID) {
        return;
    }
    float bx = 0.0f;
    float by = 0.0f;
    float bw = 0.0f;
    float bh = 0.0f;
    if (m_historyButton != R_INVALID_ID) {
        Rwidget_get_rect(m_historyButton, &bx, &by, &bw, &bh);
    }
    const float popupX = std::max(8.0f, bx + bw - kHistoryPopupWidth);
    const float popupY = by + bh + 8.0f;
    Rpopup_open(window, m_historyPopup, popupX, popupY, nullptr, nullptr);
}

void ChatPage::showWelcomeHint()
{
    appendMessageBubble("assistant", Rtr("chat.welcome"));
}

void ChatPage::refreshLocale()
{
    rebuildTabBar();
    refreshModelStatus();
    if (m_input != R_INVALID_ID) {
        Rtext_editor_set_placeholder(m_input, Rtr("chat.placeholder"));
    }
    if (m_clearButton != R_INVALID_ID) {
        Rwidget_set_tooltip(m_clearButton, Rtr("chat.clear"));
    }
    if (m_historyButton != R_INVALID_ID) {
        Rwidget_set_tooltip(m_historyButton, Rtr("chat.history_tip"));
    }
    populateReasoningCombo();
    updateVoiceButton();
    updateContextIndicator();
    if (m_scrollBottomBtn != R_INVALID_ID) {
        Rwidget_set_tooltip(m_scrollBottomBtn, Rtr("chat.scroll_to_bottom"));
    }
    if (m_voiceCallOverlay) {
        m_voiceCallOverlay->refreshLocale();
        m_voiceCallOverlay->update(Rtr(m_voiceCallStatusKey.c_str()),
                                   m_voiceCallState.load() ==
                                       VoiceCallState::Speaking,
                                   m_voiceWaveState);
    }
    if (activeTab().messages.empty()) {
        renderActiveTabMessages();
    }
    if (m_historyPopup != R_INVALID_ID && Rpopup_is_open(m_historyPopup)) {
        rebuildHistoryPopup();
    }
}

ChatPage::~ChatPage()
{
    if (m_alive) {
        m_alive->store(false);
    }
    stopVoiceCall();
    m_voiceCallOverlay.reset();
    Raction_unbind("chat.clear");
    Raction_unbind("chat.history");
    Raction_unbind("chat.send");
    Raction_unbind("chat.remove_attachment");
    Raction_unbind("chat.voice");
    Raction_unbind("chat.voice_call_toggle");
    Raction_unbind("chat.voice_call_interrupt");
    Raction_unbind("chat.scroll_to_bottom");
    for (auto &[id, worker] : m_workers) {
        (void)id;
        if (worker.joinable()) {
            worker.request_stop();
            worker.join();
        }
    }
    for (auto &[id, worker] : m_titleWorkers) {
        (void)id;
        if (worker.joinable()) {
            worker.request_stop();
            worker.join();
        }
    }
    if (m_voiceWorker.joinable()) {
        m_voiceWorker.join();
    }
    if (m_historyPopup != R_INVALID_ID) {
        if (Rpopup_is_open(m_historyPopup)) {
            Rpopup_close(m_historyPopup, 0);
        }
        Rwidget_destroy(m_historyPopup);
        m_historyPopup = R_INVALID_ID;
    }
    if (m_messageMenu != R_INVALID_ID) {
        if (Rpopup_is_open(m_messageMenu)) {
            Rpopup_close(m_messageMenu, 0);
        }
        Rwidget_destroy(m_messageMenu);
        m_messageMenu = R_INVALID_ID;
    }
    for (Rid *texture :
         {&m_micTexture, &m_stopTexture, &m_callTexture, &m_hangupTexture,
          &m_sendTexture, &m_busyTexture, &m_scrollBottomTexture})
    {
        if (*texture != R_INVALID_ID) {
            Rtexture_destroy(*texture);
            *texture = R_INVALID_ID;
        }
    }
}

void ChatPage::refreshTheme()
{
    styleThemeCard(m_headerBorder);
    styleThemeCard(m_contentBorder, 0.72f);
    styleChatInput();
    rebuildTabBar();
    styleHistoryPopup();
    updateContextIndicator();
    renderActiveTabMessages();
    if (m_voiceCallOverlay) {
        m_voiceCallOverlay->refreshTheme();
    }
}

void ChatPage::buildUi()
{
    m_root = loadXmlWidget("ui/chat_page.xml");
    if (m_root == R_INVALID_ID) {
        m_root = Rwidget_create(R_WIDGET_VBOX);
        return;
    }

    m_headerBorder = Rwidget_find(m_root, "chatHeaderBorder");
    m_tabsScroll = Rwidget_find(m_root, "tabsScroll");
    m_tabsBox = Rwidget_find(m_root, "tabsBox");
    m_contentBorder = Rwidget_find(m_root, "chatContentBorder");
    m_inputBorder = Rwidget_find(m_root, "chatInputBorder");
    m_clearButton = Rwidget_find(m_root, "clearButton");
    m_historyButton = Rwidget_find(m_root, "historyButton");
    m_scrollBox = Rwidget_find(m_root, "chatScroll");
    m_messagesBox = Rwidget_find(m_root, "messagesBox");
    m_scrollBottomWrap = Rwidget_find(m_root, "scrollBottomWrap");
    m_scrollBottomBtn = Rwidget_find(m_root, "scrollBottomBtn");
    m_scrollBottomIcon = Rwidget_find(m_root, "scrollBottomIcon");
    if (m_scrollBottomWrap != R_INVALID_ID) {
        Rwidget_set_visibility(m_scrollBottomWrap, R_COLLAPSED);
    }
    m_input = Rwidget_find(m_root, "chatInput");
    m_sendButton = Rwidget_find(m_root, "sendButton");
    m_sendIcon = Rwidget_find(m_root, "sendButtonIcon");
    m_voiceButton = Rwidget_find(m_root, "voiceInputBtn");
    m_voiceIcon = Rwidget_find(m_root, "voiceInputIcon");
    m_voiceCallButton = Rwidget_find(m_root, "voiceCallBtn");
    m_voiceCallIcon = Rwidget_find(m_root, "voiceCallIcon");
    m_voiceCallBar = Rwidget_find(m_root, "voiceCallBar");
    m_voiceCallStatusLabel = Rwidget_find(m_root, "voiceCallStatusLabel");
    m_voiceCallWave = Rwidget_find(m_root, "voiceCallWave");
    m_voiceCallInterruptBtn = Rwidget_find(m_root, "voiceCallInterruptBtn");
    m_voiceCallEndBtn = Rwidget_find(m_root, "voiceCallEndBtn");
    m_voiceCallEndIcon = Rwidget_find(m_root, "voiceCallEndIcon");
    if (m_voiceCallBar != R_INVALID_ID) {
        Rwidget_set_visibility(m_voiceCallBar, R_COLLAPSED);
    }
    if (m_voiceCallWave != R_INVALID_ID) {
        Rcustom_set_paint_callback(
            m_voiceCallWave, &ChatPage::voiceWavePaintEntry, &m_voiceWaveState);
    }
    m_voiceCallOverlay = std::make_unique<VoiceCallOverlay>();
    m_voiceCallOverlay->setCallbacks([this] { stopVoiceCall(); },
                                     [this] { interruptVoiceCallPlayback(); },
                                     [this] {
                                         if (m_onRestoreWindow) {
                                             m_onRestoreWindow();
                                         }
                                     });
    m_modelCombo = Rwidget_find(m_root, "modelCombo");
    m_reasoningCombo = Rwidget_find(m_root, "reasoningEffortCombo");
    m_contextRing = Rwidget_find(m_root, "contextIndicator");
    m_attachmentBar = Rwidget_find(m_root, "attachmentBar");
    m_attachmentLabel = Rwidget_find(m_root, "attachmentLabel");
    m_attachmentRemoveBtn = Rwidget_find(m_root, "attachmentRemoveBtn");
    if (m_attachmentBar != R_INVALID_ID) {
        Rwidget_set_visibility(m_attachmentBar, R_COLLAPSED);
    }
    m_micTexture = createSvgTexture(kMicSvg);
    m_stopTexture = createSvgTexture(kStopSvg);
    m_callTexture = createSvgTexture(kCallSvg);
    m_hangupTexture = createSvgTexture(kHangupSvg);
    m_sendTexture = createSvgTexture(kSendSvg);
    m_busyTexture = createSvgTexture(kBusySvg);
    m_scrollBottomTexture = createSvgTexture(kArrowDownSvg);
    if (m_voiceIcon != R_INVALID_ID && m_micTexture != R_INVALID_ID) {
        Rimage_set_texture(m_voiceIcon, m_micTexture);
    }
    if (m_voiceCallIcon != R_INVALID_ID && m_callTexture != R_INVALID_ID) {
        Rimage_set_texture(m_voiceCallIcon, m_callTexture);
    }
    if (m_voiceCallEndIcon != R_INVALID_ID && m_stopTexture != R_INVALID_ID) {
        Rimage_set_texture(m_voiceCallEndIcon, m_stopTexture);
    }
    if (m_sendIcon != R_INVALID_ID && m_sendTexture != R_INVALID_ID) {
        Rimage_set_texture(m_sendIcon, m_sendTexture);
    }
    if (m_scrollBottomIcon != R_INVALID_ID &&
        m_scrollBottomTexture != R_INVALID_ID)
    {
        Rimage_set_texture(m_scrollBottomIcon, m_scrollBottomTexture);
    }
    if (m_contextRing != R_INVALID_ID) {
        Rcustom_set_paint_callback(m_contextRing,
                                   &ChatPage::contextRingPaintEntry,
                                   &m_contextRingState);
    }
    if (m_modelCombo != R_INVALID_ID) {
        Rcombo_box_set_changed_callback(
            m_modelCombo,
            [](Rid, int index, void *userData) {
                static_cast<ChatPage *>(userData)->onModelChanged(index);
            },
            this);
    }
    populateReasoningCombo();
    if (m_reasoningCombo != R_INVALID_ID) {
        Rcombo_box_set_changed_callback(
            m_reasoningCombo,
            [](Rid, int index, void *userData) {
                static_cast<ChatPage *>(userData)->onReasoningEffortChanged(
                    index);
            },
            this);
    }
    if (m_input != R_INVALID_ID) {
        Rwidget_set_event_callback(
            m_input,
            [](Rid, const REvent *event, void *userData) -> int {
                return static_cast<ChatPage *>(userData)->chatInputEvent(event);
            },
            this);
    }

    styleThemeCard(m_headerBorder);
    styleThemeCard(m_contentBorder, 0.72f);
    styleChatInput();

    Raction_bind(
        "chat.clear",
        [](Rid, const char *, void *userData) {
            static_cast<ChatPage *>(userData)->createNewTab();
        },
        this);
    Raction_bind(
        "chat.history",
        [](Rid, const char *, void *userData) {
            static_cast<ChatPage *>(userData)->showHistoryPopup();
        },
        this);
    Raction_bind(
        "chat.send",
        [](Rid, const char *, void *userData) {
            static_cast<ChatPage *>(userData)->submitCurrentInput();
        },
        this);
    Raction_bind(
        "chat.remove_attachment",
        [](Rid, const char *, void *userData) {
            static_cast<ChatPage *>(userData)->removeAttachment();
        },
        this);
    Raction_bind(
        "chat.voice",
        [](Rid, const char *, void *userData) {
            static_cast<ChatPage *>(userData)->toggleVoiceInput();
        },
        this);
    Raction_bind(
        "chat.voice_call_toggle",
        [](Rid, const char *, void *userData) {
            static_cast<ChatPage *>(userData)->toggleVoiceCall();
        },
        this);
    Raction_bind(
        "chat.voice_call_interrupt",
        [](Rid, const char *, void *userData) {
            static_cast<ChatPage *>(userData)->interruptVoiceCallPlayback();
        },
        this);
    Raction_bind(
        "chat.scroll_to_bottom",
        [](Rid, const char *, void *userData) {
            auto *page = static_cast<ChatPage *>(userData);
            if (page->m_scrollBox != R_INVALID_ID) {
                Rscroll_box_scroll_to_end(page->m_scrollBox);
            }
            page->m_scrollBottomVisible = false;
            if (page->m_scrollBottomWrap != R_INVALID_ID) {
                Rwidget_set_visibility(page->m_scrollBottomWrap, R_COLLAPSED);
            }
        },
        this);
}

void ChatPage::attachScreenshot(std::string base64Png)
{
    if (base64Png.empty()) {
        return;
    }
    activeTab().pendingImageBase64 = std::move(base64Png);
    updateAttachmentBar();
    if (m_input != R_INVALID_ID) {
        Rwidget_focus(m_input);
    }
}

void ChatPage::removeAttachment()
{
    activeTab().pendingImageBase64.clear();
    updateAttachmentBar();
    if (m_input != R_INVALID_ID) {
        Rwidget_focus(m_input);
    }
}

void ChatPage::updateAttachmentBar()
{
    if (m_attachmentBar == R_INVALID_ID) {
        return;
    }
    if (activeTab().pendingImageBase64.empty()) {
        Rwidget_set_visibility(m_attachmentBar, R_COLLAPSED);
    }
    else {
        if (m_attachmentLabel != R_INVALID_ID) {
            Rlabel_set_text(m_attachmentLabel,
                            Rtr("chat.attachment.screenshot"));
        }
        Rwidget_set_visibility(m_attachmentBar, R_VISIBLE);
    }
}

void ChatPage::populateModelCombo()
{
    if (m_modelCombo == R_INVALID_ID) {
        return;
    }
    std::string currentModel;
    std::string providerId;
    std::vector<std::string> modelIds;
    if (m_configStore) {
        const auto doc = m_configStore->document();
        const auto settings = doc.value("settings", nlohmann::json::object());
        providerId = settings.value("llmProviderId", std::string{});
        const auto presets = doc.value("llmPresets", nlohmann::json::object());
        if (presets.is_object() && presets.contains(providerId) &&
            presets.at(providerId).is_object())
        {
            const auto &provider = presets.at(providerId);
            currentModel = provider.value("currentModel", std::string{});
            if (provider.contains("models") &&
                provider.at("models").is_object())
            {
                for (const auto &[key, value] : provider.at("models").items()) {
                    (void)value;
                    modelIds.push_back(key);
                }
            }
        }
    }
    if (!currentModel.empty() && std::find(modelIds.begin(), modelIds.end(),
                                           currentModel) == modelIds.end())
    {
        modelIds.push_back(currentModel);
    }
    std::sort(modelIds.begin(), modelIds.end());
    Rcombo_box_clear_items(m_modelCombo);
    int selectedIndex = -1;
    for (std::size_t i = 0; i < modelIds.size(); ++i) {
        Rcombo_box_add_item(m_modelCombo, modelIds[i].c_str());
        if (modelIds[i] == currentModel) {
            selectedIndex = static_cast<int>(i);
        }
    }
    if (currentModel.empty()) {
        Rcombo_box_set_selected(m_modelCombo, -1);
        Rwidget_set_tooltip(m_modelCombo, Rtr("chat.model.unconfigured"));
        return;
    }
    Rcombo_box_set_selected(m_modelCombo, selectedIndex);
    const char *modelArg = currentModel.c_str();
    Rwidget_set_tooltip(m_modelCombo,
                        Rtr_format("chat.model.active", &modelArg, 1));
}

void ChatPage::onModelChanged(int index)
{
    if (!m_configStore || m_modelCombo == R_INVALID_ID) {
        return;
    }
    const char *text = index >= 0
                           ? Rcombo_box_get_item_text(m_modelCombo, index)
                           : Rcombo_box_get_text(m_modelCombo);
    applyModelSelection(text ? text : "");
}

void ChatPage::applyModelSelection(const std::string &model)
{
    if (!m_configStore) {
        return;
    }
    const auto first = model.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return;
    }
    const auto last = model.find_last_not_of(" \t\r\n");
    const std::string trimmed = model.substr(first, last - first + 1);
    if (trimmed.empty() || trimmed.size() > 256) {
        return;
    }
    const auto doc = m_configStore->document();
    const auto settings = doc.value("settings", nlohmann::json::object());
    const auto providerId = settings.value("llmProviderId", std::string{});
    const auto presets = doc.value("llmPresets", nlohmann::json::object());
    if (!presets.is_object() || !presets.contains(providerId) ||
        !presets.at(providerId).is_object())
    {
        return;
    }
    const auto &provider = presets.at(providerId);
    if (provider.value("currentModel", std::string{}) == trimmed) {
        return;
    }
    const auto endpoint = provider.value("endpoint", std::string{});
    if (endpoint.empty()) {
        return;
    }
    const auto apiKey = provider.value("apiKey", std::string{});
    auto updated = m_configStore->updateLlmProvider(
        core::LlmProviderUpdate{endpoint, trimmed, apiKey});
    if (!updated) {
        spdlog::warn("[chat] Failed to switch model to '{}': {}", trimmed,
                     updated.error());
        return;
    }
    if (m_modelCombo != R_INVALID_ID) {
        const char *modelArg = trimmed.c_str();
        Rwidget_set_tooltip(m_modelCombo,
                            Rtr_format("chat.model.active", &modelArg, 1));
    }
    if (m_onConfigUpdated) {
        m_onConfigUpdated();
    }
}

void ChatPage::contextRingPaintEntry(Rid, RPainter *painter, float width,
                                     float height, void *userData)
{
    auto *state = static_cast<ContextRingState *>(userData);
    if (!state || !painter || width <= 0.0f || height <= 0.0f) {
        return;
    }
    constexpr float kStroke = 2.5f;
    const float cx = width * 0.5f;
    const float cy = height * 0.5f;
    const float diameter = std::min(width, height) - 2.0f;
    if (diameter <= kStroke * 2.0f) {
        return;
    }
    const float radius = (diameter - kStroke) * 0.5f;
    Rdraw_rect_outline(painter, cx - diameter * 0.5f, cy - diameter * 0.5f,
                       diameter, diameter, diameter * 0.5f, kStroke,
                       state->trackR, state->trackG, state->trackB,
                       state->trackA);

    const float progress = std::clamp(state->value, 0.0f, 1.0f);
    if (progress <= 0.001f) {
        return;
    }
    if (progress >= 0.999f) {
        Rdraw_rect_outline(painter, cx - diameter * 0.5f, cy - diameter * 0.5f,
                           diameter, diameter, diameter * 0.5f, kStroke,
                           state->fillR, state->fillG, state->fillB,
                           state->fillA);
        return;
    }
    constexpr float kPi = 3.14159265358979323846f;
    const float totalAngle = progress * 2.0f * kPi;
    const int arcCount =
        std::max(1, static_cast<int>(std::ceil(totalAngle / (kPi * 0.5f))));
    const float step = totalAngle / static_cast<float>(arcCount);
    const float handle = (4.0f / 3.0f) * std::tan(step * 0.25f) * radius;
    const float startAngle = -kPi * 0.5f;
    for (int i = 0; i < arcCount; ++i) {
        const float a0 = startAngle + step * static_cast<float>(i);
        const float a1 = a0 + step;
        const float cos0 = std::cos(a0);
        const float sin0 = std::sin(a0);
        const float cos1 = std::cos(a1);
        const float sin1 = std::sin(a1);
        const float x0 = cx + radius * cos0;
        const float y0 = cy + radius * sin0;
        const float x1 = cx + radius * cos1;
        const float y1 = cy + radius * sin1;
        const float cx0 = x0 - sin0 * handle;
        const float cy0 = y0 + cos0 * handle;
        const float cx1 = x1 + sin1 * handle;
        const float cy1 = y1 - cos1 * handle;
        Rdraw_curve(painter, x0, y0, cx0, cy0, cx1, cy1, x1, y1, kStroke,
                    state->fillR, state->fillG, state->fillB, state->fillA);
    }
}

void ChatPage::populateReasoningCombo()
{
    if (m_reasoningCombo == R_INVALID_ID) {
        return;
    }
    const int previous =
        std::clamp(Rcombo_box_get_selected(m_reasoningCombo), 0,
                   static_cast<int>(kReasoningLabelKeys.size()) - 1);
    Rcombo_box_clear_items(m_reasoningCombo);
    for (const char *key : kReasoningLabelKeys) {
        const std::string text = std::string("✨ ") + Rtr(key);
        Rcombo_box_add_item(m_reasoningCombo, text.c_str());
    }
    int selected = previous;
    if (m_configStore) {
        const auto current = m_configStore->state().value(
            "assistantReasoningEffort", std::string{"default"});
        for (std::size_t i = 0; i < kReasoningIds.size(); ++i) {
            if (current == kReasoningIds[i]) {
                selected = static_cast<int>(i);
                break;
            }
        }
    }
    Rcombo_box_set_selected(m_reasoningCombo, selected);
}

void ChatPage::onReasoningEffortChanged(int index)
{
    if (!m_configStore || index < 0 ||
        index >= static_cast<int>(kReasoningIds.size()))
    {
        return;
    }
    std::string error;
    if (!m_configStore->applyPatch(
            {{"assistantReasoningEffort",
              kReasoningIds[static_cast<std::size_t>(index)]}},
            error))
    {
        spdlog::warn("[chat] Failed to save reasoning effort: {}", error);
    }
}

void ChatPage::updateContextIndicator()
{
    std::size_t bytes = 0;
    for (const auto &message : activeTab().messages) {
        if (!message.isError &&
            (message.role == "user" || message.role == "assistant"))
        {
            bytes += message.content.size();
        }
    }
    const int percent = static_cast<int>(
        std::min<std::size_t>(100, (bytes * 100 + kContextCapacityBytes / 2) /
                                       kContextCapacityBytes));
    float tr = 0.5f;
    float tg = 0.5f;
    float tb = 0.5f;
    float ta = 1.0f;
    Rtheme_get_color(R_COLOR_BORDER, &tr, &tg, &tb, &ta);
    m_contextRingState.trackR = tr;
    m_contextRingState.trackG = tg;
    m_contextRingState.trackB = tb;
    m_contextRingState.trackA = ta * 0.55f;
    float fr = 0.2f;
    float fg = 0.45f;
    float fb = 0.85f;
    float fa = 1.0f;
    Rtheme_get_color(R_COLOR_ACCENT, &fr, &fg, &fb, &fa);
    m_contextRingState.fillR = fr;
    m_contextRingState.fillG = fg;
    m_contextRingState.fillB = fb;
    m_contextRingState.fillA = fa;
    m_contextRingState.value = static_cast<float>(percent) / 100.0f;
    if (m_contextRing != R_INVALID_ID) {
        const auto &tab = activeTab();
        const std::string percentStr = std::to_string(percent);
        const std::string bytesStr = std::to_string(bytes);
        const std::string capacityStr = std::to_string(kContextCapacityBytes);
        const char *args[3] = {percentStr.c_str(), bytesStr.c_str(),
                               capacityStr.c_str()};
        std::string tooltip = Rtr_format("chat.context_tooltip", args, 3);
        const std::string inStr = std::to_string(tab.inputTokens);
        const std::string outStr = std::to_string(tab.outputTokens);
        const std::string cachedStr = std::to_string(tab.cachedTokens);
        const int hitRate =
            tab.inputTokens > 0
                ? static_cast<int>(std::min<std::uint64_t>(
                      100, (tab.cachedTokens * 100 + tab.inputTokens / 2) /
                               tab.inputTokens))
                : 0;
        const std::string hitRateStr = std::to_string(hitRate);
        const char *inArgs[1] = {inStr.c_str()};
        const char *outArgs[1] = {outStr.c_str()};
        const char *cachedArgs[2] = {cachedStr.c_str(), hitRateStr.c_str()};
        tooltip += "\n";
        tooltip += Rtr_format("chat.context_tokens_in", inArgs, 1);
        tooltip += "\n";
        tooltip += Rtr_format("chat.context_tokens_out", outArgs, 1);
        tooltip += "\n";
        tooltip += Rtr_format("chat.context_tokens_cached", cachedArgs, 2);
        Rwidget_set_tooltip(m_contextRing, tooltip.c_str());
        Rwidget_invalidate(m_contextRing);
    }
}

void ChatPage::updateVoiceButton()
{
    if (m_voiceButton == R_INVALID_ID) {
        return;
    }
    if (m_voiceIcon != R_INVALID_ID) {
        Rid texture = m_micTexture;
        if (m_voiceBusy && m_busyTexture != R_INVALID_ID) {
            texture = m_busyTexture;
        }
        else if (m_voiceRecording && m_stopTexture != R_INVALID_ID) {
            texture = m_stopTexture;
        }
        if (texture != R_INVALID_ID) {
            Rimage_set_texture(m_voiceIcon, texture);
        }
        if (m_voiceRecording && !m_voiceBusy) {
            Rimage_set_tint_text(m_voiceIcon, R_FALSE);
            Rimage_set_tint_color(m_voiceIcon, 0.90f, 0.25f, 0.25f, 1.0f);
        }
        else {
            Rimage_set_tint_text(m_voiceIcon, R_TRUE);
        }
    }
    Rwidget_set_tooltip(
        m_voiceButton,
        Rtr(m_voiceRecording ? "chat.voice_recording_tip" : "chat.voice_tip"));
    Rwidget_set_enabled(m_voiceButton, m_voiceBusy ? R_FALSE : R_TRUE);
}

void ChatPage::voiceTaskEntry(void *data)
{
    std::unique_ptr<VoiceTaskResult> result(
        static_cast<VoiceTaskResult *>(data));
    if (!result || !result->page) {
        return;
    }
    auto *page = result->page;
    page->m_voiceBusy = false;
    if (result->starting) {
        if (result->ok) {
            page->m_voiceRecording = true;
        }
        else {
            page->m_voiceRecording = false;
            const char *errorArg = result->text.c_str();
            page->appendMessageBubble(
                "system", Rtr_format("chat.voice_failed", &errorArg, 1), true);
        }
    }
    else {
        page->m_voiceRecording = false;
        if (result->ok) {
            if (!result->text.empty() && page->m_input != R_INVALID_ID) {
                const char *existing = Rtext_editor_get_text(page->m_input);
                std::string combined = existing ? existing : "";
                if (!combined.empty()) {
                    combined += " ";
                }
                combined += result->text;
                Rtext_editor_set_text(page->m_input, combined.c_str());
                Rwidget_focus(page->m_input);
            }
        }
        else {
            const char *errorArg = result->text.c_str();
            page->appendMessageBubble(
                "system", Rtr_format("chat.voice_failed", &errorArg, 1), true);
        }
    }
    page->updateVoiceButton();
}

void ChatPage::toggleVoiceInput()
{
    if (m_voiceBusy || !m_voiceContext) {
        return;
    }
    auto context = m_voiceContext;
    const bool starting = !m_voiceRecording;
    {
        std::lock_guard lock(context->mutex);
        if (starting ? !context->start : !context->stop) {
            return;
        }
    }
    if (m_voiceWorker.joinable()) {
        m_voiceWorker.join();
    }
    m_voiceBusy = true;
    updateVoiceButton();
    m_voiceWorker = std::thread([this, context, starting]() {
        VoiceTaskResult outcome;
        outcome.page = this;
        outcome.starting = starting;
        if (starting) {
            std::function<std::expected<void, std::string>()> fn;
            {
                std::lock_guard lock(context->mutex);
                fn = context->start;
            }
            auto started = fn ? fn()
                              : std::expected<void, std::string>(
                                    std::unexpected("voice input unavailable"));
            outcome.ok = started.has_value();
            if (!started) {
                outcome.text = started.error();
            }
        }
        else {
            std::function<std::expected<std::string, std::string>()> fn;
            {
                std::lock_guard lock(context->mutex);
                fn = context->stop;
            }
            auto stopped = fn ? fn()
                              : std::expected<std::string, std::string>(
                                    std::unexpected("voice input unavailable"));
            outcome.ok = stopped.has_value();
            outcome.text = stopped ? *stopped : stopped.error();
        }
        auto *result = new VoiceTaskResult(std::move(outcome));
        Rtask_post(&ChatPage::voiceTaskEntry, result);
    });
}

core::LlmConfig ChatPage::loadLlmConfig() const
{
    if (!m_configStore) {
        return {};
    }
    return core::loadLlmConfig(*m_configStore);
}

void ChatPage::refreshModelStatus()
{
    populateModelCombo();
}

void ChatPage::appendMessageBubble(const std::string &role,
                                   const std::string &text, bool isError,
                                   const std::string &outline, int toolCount,
                                   std::size_t messageIndex)
{
    Rid card = Rwidget_create(R_WIDGET_BORDER);
    Rborder_set_padding(card, 14.0f, 10.0f, 14.0f, 10.0f);
    Rborder_set_corner_radius(card, kBubbleCornerRadius, kBubbleCornerRadius,
                              kBubbleCornerRadius, kBubbleCornerRadius);

    const bool isUser = (role == "user");
    if (isError) {
        // Use a subtle theme-adaptive red tint so text always stays legible
        // on both light and dark themes.
        float tr = 0.0f, tg = 0.0f, tb = 0.0f, ta = 1.0f;
        Rtheme_get_color(R_COLOR_TEXT, &tr, &tg, &tb, &ta);
        const bool darkTheme = (0.299f * tr + 0.587f * tg + 0.114f * tb) > 0.5f;
        Rborder_set_material(card, R_MATERIAL_SOLID);
        Rborder_set_background(card, 0.86f, 0.24f, 0.24f,
                               darkTheme ? 0.22f : 0.10f);
        Rborder_set_outline(card, 1.0f, 0.86f, 0.24f, 0.24f,
                            darkTheme ? 0.55f : 0.40f);
    }
    else if (isUser) {
        float ar = 0.20f, ag = 0.45f, ab = 0.85f, aa = 1.0f;
        Rtheme_get_color(R_COLOR_ACCENT, &ar, &ag, &ab, &aa);
        Rborder_set_material(card, Rtheme_get_material());
        Rborder_set_background(card, ar, ag, ab, 0.24f);
        Rborder_set_outline(card, 1.0f, ar, ag, ab, 0.55f);
    }
    else {
        styleThemeCard(card);
    }

    Rid contentBox = Rwidget_create(R_WIDGET_VBOX);
    Rpanel_set_spacing(contentBox, 4.0f);

    if (!outline.empty()) {
        int count = toolCount;
        if (count <= 0) {
            count = 1;
            for (const char c : outline) {
                if (c == '\n') {
                    ++count;
                }
            }
        }
        const std::string countStr = std::to_string(count);
        const char *countArg = countStr.c_str();
        const std::string title = Rtr_format("chat.tool_calls", &countArg, 1);

        Rid expander = Rwidget_create(R_WIDGET_EXPANDER);
        Rexpander_set_title(expander, title.c_str());
        Rexpander_set_expanded(expander, R_FALSE);

        Rid detailsBorder = Rwidget_create(R_WIDGET_BORDER);
        Rborder_set_padding(detailsBorder, 12.0f, 4.0f, 12.0f, 8.0f);
        Rid outlineLabel = Rlabel_create(outline.c_str());
        Rlabel_set_text_size(outlineLabel, 12.0f);
        Rlabel_set_wrap(outlineLabel, R_TRUE);
        Rlabel_set_selectable(outlineLabel, R_TRUE);
        styleMutedLabel(outlineLabel);
        Rslot_set_halign(outlineLabel, R_HALIGN_FILL);
        Rwidget_add_child(detailsBorder, outlineLabel);
        Rwidget_add_child(expander, detailsBorder);
        Rwidget_add_child(contentBox, expander);
        Rslot_set_halign(expander, R_HALIGN_FILL);

        Rid sep = Rwidget_create(R_WIDGET_SEPARATOR);
        Rwidget_add_child(contentBox, sep);
    }

    Rid bodyLabel = Rlabel_create(text.c_str());
    Rlabel_set_wrap(bodyLabel, R_TRUE);
    Rlabel_set_selectable(bodyLabel, R_TRUE);
    if (!isUser && !isError) {
        Rlabel_set_markdown(bodyLabel, R_TRUE);
    }
    Rwidget_add_child(contentBox, bodyLabel);
    Rslot_set_halign(bodyLabel, R_HALIGN_FILL);

    Rwidget_add_child(card, contentBox);
    if (isUser && messageIndex != std::string::npos) {
        auto payload = std::make_unique<MessageContextPayload>(
            MessageContextPayload{this, activeTab().id, messageIndex});
        Rwidget_set_event_callback(card, &ChatPage::userBubbleEventEntry,
                                   payload.get());
        Rwidget_set_event_callback(bodyLabel, &ChatPage::userBubbleEventEntry,
                                   payload.get());
        m_messageContextPayloads.push_back(std::move(payload));
    }
    Rwidget_add_child(m_messagesBox, card);
    Rslot_set_halign(card, R_HALIGN_FILL);

    Rscroll_box_scroll_to_end(m_scrollBox);
}

void ChatPage::showUserMessageMenu(const std::string &tabId,
                                   std::size_t messageIndex, float x, float y)
{
    auto *tab = findOpenTab(tabId);
    if (!tab || messageIndex >= tab->messages.size() ||
        tab->messages[messageIndex].role != "user")
    {
        return;
    }
    const Rid window =
        m_window != R_INVALID_ID ? m_window : Rwidget_get_window(m_root);
    if (window == R_INVALID_ID) {
        return;
    }
    if (m_messageMenu != R_INVALID_ID) {
        if (Rpopup_is_open(m_messageMenu)) {
            Rpopup_close(m_messageMenu, 0);
        }
        Rwidget_destroy(m_messageMenu);
        m_messageMenu = R_INVALID_ID;
    }
    m_menuActionPayloads.clear();
    m_messageMenu = Rwidget_create(R_WIDGET_MENU);

    Rid copyItem = Rmenu_add_item(m_messageMenu, Rtr("chat.message.copy"));
    Rmenu_item_set_icon(copyItem, Ricon_get("copy"), 0.0f, 0.0f, 1.0f, 1.0f,
                        R_TRUE);
    auto copyPayload =
        std::make_unique<ButtonActionPayload>(ButtonActionPayload{
            this, DeferredActionKind::CopyMessage, tabId, messageIndex});
    Rmenu_item_set_clicked_callback(copyItem, &ChatPage::menuItemActionCallback,
                                    copyPayload.get());
    m_menuActionPayloads.push_back(std::move(copyPayload));

    Rid retryItem = Rmenu_add_item(m_messageMenu, Rtr("chat.message.retry"));
    Rmenu_item_set_icon(retryItem, Ricon_get("refresh"), 0.0f, 0.0f, 1.0f, 1.0f,
                        R_TRUE);
    if (tab->busy) {
        Rwidget_set_enabled(retryItem, R_FALSE);
    }
    auto retryPayload =
        std::make_unique<ButtonActionPayload>(ButtonActionPayload{
            this, DeferredActionKind::RetryMessage, tabId, messageIndex});
    Rmenu_item_set_clicked_callback(
        retryItem, &ChatPage::menuItemActionCallback, retryPayload.get());
    m_menuActionPayloads.push_back(std::move(retryPayload));

    Rmenu_open(m_messageMenu, window, x, y);
}

void ChatPage::copyMessageText(const std::string &tabId,
                               std::size_t messageIndex)
{
    auto *tab = findOpenTab(tabId);
    if (!tab || messageIndex >= tab->messages.size()) {
        return;
    }
    setClipboardText(tab->messages[messageIndex].content);
}

void ChatPage::retryFromMessage(const std::string &tabId,
                                std::size_t messageIndex)
{
    if (activeTab().id != tabId) {
        switchToTab(tabId);
    }
    auto &tab = activeTab();
    if (tab.id != tabId || tab.busy || messageIndex >= tab.messages.size() ||
        tab.messages[messageIndex].role != "user")
    {
        return;
    }
    tab.messages.resize(messageIndex + 1);
    tab.updatedAt = core::currentUnixSeconds();
    saveSessions();
    renderActiveTabMessages();
    updateContextIndicator();
    startChatRequestForActiveTab();
}

void ChatPage::appendThinkingCard(const std::string &outline)
{
    m_thinkingCard = Rwidget_create(R_WIDGET_BORDER);
    Rborder_set_padding(m_thinkingCard, 14.0f, 10.0f, 14.0f, 10.0f);
    Rborder_set_corner_radius(m_thinkingCard, kBubbleCornerRadius,
                              kBubbleCornerRadius, kBubbleCornerRadius,
                              kBubbleCornerRadius);
    styleThemeCard(m_thinkingCard);
    Rid thinkingBox = Rwidget_create(R_WIDGET_VBOX);
    Rpanel_set_spacing(thinkingBox, 4.0f);
    Rid thinkingLabel = Rlabel_create(Rtr("chat.thinking"));
    styleMutedLabel(thinkingLabel);
    Rwidget_add_child(thinkingBox, thinkingLabel);
    m_thinkingOutlineLabel = Rlabel_create(outline.c_str());
    Rlabel_set_text_size(m_thinkingOutlineLabel, 12.0f);
    Rlabel_set_wrap(m_thinkingOutlineLabel, R_TRUE);
    styleMutedLabel(m_thinkingOutlineLabel);
    Rwidget_add_child(thinkingBox, m_thinkingOutlineLabel);
    Rslot_set_halign(m_thinkingOutlineLabel, R_HALIGN_FILL);
    Rwidget_add_child(m_thinkingCard, thinkingBox);
    Rwidget_add_child(m_messagesBox, m_thinkingCard);
    Rslot_set_halign(m_thinkingCard, R_HALIGN_FILL);
}

void ChatPage::requestConversationTitle(const std::string &tabId,
                                        const core::LlmConfig &config,
                                        const std::string &userText,
                                        const std::string &assistantReply)
{
    auto *tab = findOpenTab(tabId);
    if (!tab || tab->titleRequested || userText.empty() ||
        config.endpoint.empty() || config.model.empty())
    {
        return;
    }
    tab->titleRequested = true;
    if (auto it = m_titleWorkers.find(tabId); it != m_titleWorkers.end()) {
        if (it->second.joinable()) {
            it->second.request_stop();
            it->second.join();
        }
        m_titleWorkers.erase(it);
    }
    m_titleWorkers[tabId] = std::jthread([this, tabId, config, userText,
                                          assistantReply](std::stop_token) {
        core::CprHttpClient http;
        auto result =
            core::generateChatTitle(http, config, userText, assistantReply);
        if (!result) {
            spdlog::debug("[chat] Title generation skipped: {}",
                          result.error());
            return;
        }
        {
            std::lock_guard lock(m_replyMutex);
            m_pendingTitles.push_back(PendingTitle{tabId, std::move(*result)});
        }
        Rwake_up();
    });
}

void ChatPage::setBusy(bool busy)
{
    Rwidget_set_enabled(m_sendButton, busy ? R_FALSE : R_TRUE);
    if (m_sendIcon != R_INVALID_ID) {
        const Rid texture = (busy && m_busyTexture != R_INVALID_ID)
                                ? m_busyTexture
                                : m_sendTexture;
        if (texture != R_INVALID_ID) {
            Rimage_set_texture(m_sendIcon, texture);
        }
    }
    Rwidget_set_tooltip(m_sendButton, Rtr(busy ? "chat.sending" : "chat.send"));
}

int ChatPage::chatInputEvent(const REvent *event)
{
    if (!event || event->type != R_EVENT_KEY_DOWN) {
        return R_FALSE;
    }
    if (event->key != R_KEY_ENTER && event->key != R_KEY_KP_ENTER) {
        return R_FALSE;
    }
    if (event->repeat) {
        return R_TRUE;
    }
    if ((event->modifiers &
         (R_MOD_SHIFT | R_MOD_CTRL | R_MOD_ALT | R_MOD_SUPER)) != 0)
    {
        return R_FALSE;
    }
    if (Rwindow_get_text_composition(event->window, nullptr, nullptr)) {
        return R_FALSE;
    }
    submitCurrentInput();
    return R_TRUE;
}

void ChatPage::styleChatInput()
{
    if (m_inputBorder != R_INVALID_ID) {
        float r = 0.0f;
        float g = 0.0f;
        float b = 0.0f;
        float a = 1.0f;
        Rtheme_get_color(R_COLOR_INPUT, &r, &g, &b, &a);
        Rborder_set_material(m_inputBorder, R_MATERIAL_SOLID);
        Rborder_set_background(m_inputBorder, r, g, b, 0.96f);
        float br = 0.5f;
        float bg = 0.5f;
        float bb = 0.5f;
        float ba = 1.0f;
        Rtheme_get_color(R_COLOR_BORDER, &br, &bg, &bb, &ba);
        Rborder_set_outline(m_inputBorder, 1.0f, br, bg, bb, ba * 0.8f);
        Rborder_set_shadow(m_inputBorder, 18.0f, 0.0f, 6.0f);
    }
    if (m_input != R_INVALID_ID) {
        Rwidget_set_material(m_input, R_MATERIAL_SOLID);
        Rwidget_set_color(m_input, R_COLOR_INPUT, 0.0f, 0.0f, 0.0f, 0.0f);
        Rwidget_set_color(m_input, R_COLOR_BORDER, 0.0f, 0.0f, 0.0f, 0.0f);
        Rwidget_set_metric(m_input, R_METRIC_BORDER_WIDTH, 0.0f);
        Rwidget_set_metric(m_input, R_METRIC_CORNER_RADIUS, 0.0f);
    }
    float tr = 0.2f;
    float tg = 0.2f;
    float tb = 0.2f;
    float ta = 1.0f;
    Rtheme_get_color(R_COLOR_TEXT, &tr, &tg, &tb, &ta);
    for (Rid combo : {m_modelCombo, m_reasoningCombo}) {
        if (combo == R_INVALID_ID) {
            continue;
        }
        Rwidget_set_metric(combo, R_METRIC_CORNER_RADIUS, 14.0f);
        // Hide the accent badge behind the macOS pop-up chevrons so the
        // composer pills match the calm input card style.
        Rwidget_set_color(combo, R_COLOR_ACCENT, 0.0f, 0.0f, 0.0f, 0.0f);
        Rwidget_set_color(combo, R_COLOR_ACCENT_TEXT, tr, tg, tb, ta * 0.6f);
    }
    for (Rid btn : {m_clearButton, m_historyButton}) {
        if (btn != R_INVALID_ID) {
            Rwidget_set_metric(btn, R_METRIC_PADDING_X, 8.0f);
            Rwidget_set_metric(btn, R_METRIC_PADDING_Y, 8.0f);
            Rwidget_set_metric(btn, R_METRIC_CORNER_RADIUS, 8.0f);
        }
    }
    if (m_voiceButton != R_INVALID_ID) {
        Rwidget_set_metric(m_voiceButton, R_METRIC_PADDING_X, 7.0f);
        Rwidget_set_metric(m_voiceButton, R_METRIC_PADDING_Y, 7.0f);
        Rwidget_set_metric(m_voiceButton, R_METRIC_CORNER_RADIUS, 16.0f);
    }
    if (m_voiceCallButton != R_INVALID_ID) {
        Rwidget_set_metric(m_voiceCallButton, R_METRIC_PADDING_X, 7.0f);
        Rwidget_set_metric(m_voiceCallButton, R_METRIC_PADDING_Y, 7.0f);
        Rwidget_set_metric(m_voiceCallButton, R_METRIC_CORNER_RADIUS, 16.0f);
    }
    if (m_voiceCallBar != R_INVALID_ID) {
        float r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;
        Rtheme_get_color(R_COLOR_INPUT, &r, &g, &b, &a);
        Rborder_set_material(m_voiceCallBar, R_MATERIAL_SOLID);
        Rborder_set_background(m_voiceCallBar, r, g, b, 0.96f);
        float br = 0.5f, bg = 0.5f, bb = 0.5f, ba = 1.0f;
        Rtheme_get_color(R_COLOR_BORDER, &br, &bg, &bb, &ba);
        Rborder_set_outline(m_voiceCallBar, 1.0f, br, bg, bb, ba * 0.8f);
        Rborder_set_shadow(m_voiceCallBar, 18.0f, 0.0f, 6.0f);
    }
    if (m_voiceCallEndBtn != R_INVALID_ID) {
        Rwidget_set_metric(m_voiceCallEndBtn, R_METRIC_PADDING_X, 11.0f);
        Rwidget_set_metric(m_voiceCallEndBtn, R_METRIC_PADDING_Y, 11.0f);
        Rwidget_set_metric(m_voiceCallEndBtn, R_METRIC_CORNER_RADIUS, 20.0f);
        Rwidget_set_color(m_voiceCallEndBtn, R_COLOR_ACCENT, 0.90f, 0.25f,
                          0.25f, 1.0f);
        Rwidget_set_color(m_voiceCallEndBtn, R_COLOR_ACCENT_HOVERED, 0.82f,
                          0.20f, 0.20f, 1.0f);
        Rwidget_set_color(m_voiceCallEndBtn, R_COLOR_ACCENT_PRESSED, 0.72f,
                          0.16f, 0.16f, 1.0f);
        Rwidget_set_color(m_voiceCallEndBtn, R_COLOR_ACCENT_TEXT, 1.0f, 1.0f,
                          1.0f, 1.0f);
    }
    if (m_sendButton != R_INVALID_ID) {
        Rwidget_set_metric(m_sendButton, R_METRIC_PADDING_X, 9.0f);
        Rwidget_set_metric(m_sendButton, R_METRIC_PADDING_Y, 6.0f);
        Rwidget_set_metric(m_sendButton, R_METRIC_CORNER_RADIUS, 10.0f);
    }
    if (m_scrollBottomWrap != R_INVALID_ID) {
        float ir = 1.0f, ig = 1.0f, ib = 1.0f, ia = 1.0f;
        Rtheme_get_color(R_COLOR_INPUT, &ir, &ig, &ib, &ia);
        Rborder_set_material(m_scrollBottomWrap, R_MATERIAL_SOLID);
        Rborder_set_background(m_scrollBottomWrap, ir, ig, ib, 0.96f);
        float br = 0.5f, bg = 0.5f, bb = 0.5f, ba = 1.0f;
        Rtheme_get_color(R_COLOR_BORDER, &br, &bg, &bb, &ba);
        Rborder_set_outline(m_scrollBottomWrap, 1.0f, br, bg, bb, ba * 0.85f);
        Rborder_set_shadow(m_scrollBottomWrap, 10.0f, 0.0f, 3.0f);
    }
    if (m_scrollBottomBtn != R_INVALID_ID) {
        Rwidget_set_metric(m_scrollBottomBtn, R_METRIC_PADDING_X, 9.0f);
        Rwidget_set_metric(m_scrollBottomBtn, R_METRIC_PADDING_Y, 9.0f);
        Rwidget_set_metric(m_scrollBottomBtn, R_METRIC_CORNER_RADIUS, 17.0f);
        Rwidget_set_metric(m_scrollBottomBtn, R_METRIC_BORDER_WIDTH, 0.0f);
    }
}

void ChatPage::updateScrollBottomButton()
{
    if (m_scrollBottomWrap == R_INVALID_ID || m_scrollBox == R_INVALID_ID ||
        m_messagesBox == R_INVALID_ID)
    {
        return;
    }
    float sx = 0.0f, sy = 0.0f, sw = 0.0f, sh = 0.0f;
    float mx = 0.0f, my = 0.0f, mw = 0.0f, mh = 0.0f;
    Rwidget_get_rect(m_scrollBox, &sx, &sy, &sw, &sh);
    Rwidget_get_rect(m_messagesBox, &mx, &my, &mw, &mh);
    float offsetX = 0.0f, offsetY = 0.0f;
    Rscroll_box_get_offset(m_scrollBox, &offsetX, &offsetY);
    const float contentH = mh + 24.0f; // Slot.Padding top (8) + bottom (16)
    const bool canScroll = (contentH > sh + 1.0f);
    const float distFromBottom = (contentH - sh) - offsetY;
    const bool show = canScroll && (distFromBottom > 36.0f);
    if (show != m_scrollBottomVisible) {
        m_scrollBottomVisible = show;
        Rwidget_set_visibility(m_scrollBottomWrap,
                               show ? R_VISIBLE : R_COLLAPSED);
    }
}

void ChatPage::shellApprovalButtonEntry(Rid button, void *userData)
{
    const int result =
        static_cast<int>(reinterpret_cast<std::intptr_t>(userData));
    Rdialog_close(button, result);
}

void ChatPage::shellApprovalTaskEntry(void *data)
{
    std::unique_ptr<ShellApprovalTask> task(
        static_cast<ShellApprovalTask *>(data));
    int decision = 0;
    if (task && task->onRestoreWindow) {
        task->onRestoreWindow();
    }
    if (task && task->window != R_INVALID_ID) {
        Rid content = Rwidget_create(R_WIDGET_BORDER);
        Rborder_set_padding(content, 18.0f, 16.0f, 18.0f, 16.0f);
        Rborder_set_corner_radius(content, 10.0f, 10.0f, 10.0f, 10.0f);
        Rborder_set_material(content, R_MATERIAL_SOLID);
        float wr = 0.0f;
        float wg = 0.0f;
        float wb = 0.0f;
        float wa = 1.0f;
        Rtheme_get_color(R_COLOR_WINDOW, &wr, &wg, &wb, &wa);
        Rborder_set_background(content, wr, wg, wb, 1.0f);
        float br = 0.5f;
        float bg = 0.5f;
        float bb = 0.5f;
        float ba = 1.0f;
        Rtheme_get_color(R_COLOR_BORDER, &br, &bg, &bb, &ba);
        Rborder_set_outline(content, 1.0f, br, bg, bb, 0.7f);

        Rid box = Rwidget_create(R_WIDGET_VBOX);
        Rpanel_set_spacing(box, 10.0f);
        Rid title = Rlabel_create(Rtr("chat.shell_approval.title"));
        Rlabel_set_text_size(title, 15.0f);
        Rwidget_add_child(box, title);
        Rid commandFrame = Rwidget_create(R_WIDGET_BORDER);
        Rborder_set_padding(commandFrame, 10.0f, 8.0f, 10.0f, 8.0f);
        Rborder_set_corner_radius(commandFrame, 8.0f, 8.0f, 8.0f, 8.0f);
        Rborder_set_material(commandFrame, R_MATERIAL_SOLID);
        float ir = 1.0f, ig = 1.0f, ib = 1.0f, ia = 1.0f;
        Rtheme_get_color(R_COLOR_INPUT, &ir, &ig, &ib, &ia);
        Rborder_set_background(commandFrame, ir, ig, ib, 0.96f);
        Rborder_set_outline(commandFrame, 1.0f, br, bg, bb, ba * 0.55f);

        int lineCount = 1;
        for (const char ch : task->command) {
            if (ch == '\n') {
                ++lineCount;
            }
        }
        const int extraWrappedLines =
            static_cast<int>(task->command.size() / 72);
        const int estimatedLines = std::max(lineCount, extraWrappedLines + 1);
        const float scrollHeight = std::clamp(
            static_cast<float>(estimatedLines) * 19.0f + 8.0f, 48.0f, 300.0f);

        Rid commandScroll = Rwidget_create(R_WIDGET_SCROLL_BOX);
        Rwidget_set_size(commandScroll, 540.0f, scrollHeight);
        Rid commandLabel = Rlabel_create(task->command.c_str());
        Rlabel_set_text_size(commandLabel, 12.5f);
        Rlabel_set_wrap(commandLabel, R_TRUE);
        Rlabel_set_selectable(commandLabel, R_TRUE);
        Rslot_set_halign(commandLabel, R_HALIGN_FILL);
        Rwidget_add_child(commandScroll, commandLabel);
        Rwidget_add_child(commandFrame, commandScroll);
        Rslot_set_halign(commandFrame, R_HALIGN_FILL);
        Rwidget_add_child(box, commandFrame);

        Rid hint = Rlabel_create(Rtr("chat.shell_approval.allow_turn_hint"));
        Rlabel_set_text_size(hint, 12.0f);
        Rlabel_set_wrap(hint, R_TRUE);
        styleMutedLabel(hint);
        Rwidget_set_max_size(hint, 540.0f, -1.0f);
        Rwidget_add_child(box, hint);

        Rid row = Rwidget_create(R_WIDGET_HBOX);
        Rpanel_set_spacing(row, 8.0f);
        Rid denyButton = Rbutton_create(Rtr("chat.shell_approval.deny"));
        Rbutton_set_clicked_callback(
            denyButton, &ChatPage::shellApprovalButtonEntry,
            reinterpret_cast<void *>(static_cast<std::intptr_t>(0)));
        Rwidget_add_child(row, denyButton);
        Rid allowOnceButton = Rbutton_create(Rtr("chat.shell_approval.allow"));
        Rbutton_set_clicked_callback(
            allowOnceButton, &ChatPage::shellApprovalButtonEntry,
            reinterpret_cast<void *>(static_cast<std::intptr_t>(1)));
        Rwidget_add_child(row, allowOnceButton);
        Rid allowTurnButton =
            Rbutton_create(Rtr("chat.shell_approval.allow_turn"));
        Rbutton_set_style(allowTurnButton, R_BUTTON_PRIMARY);
        Rbutton_set_clicked_callback(
            allowTurnButton, &ChatPage::shellApprovalButtonEntry,
            reinterpret_cast<void *>(static_cast<std::intptr_t>(2)));
        Rwidget_add_child(row, allowTurnButton);
        Rwidget_add_child(box, row);
        Rwidget_add_child(content, box);
        const int dialogResult = Rdialog_run(task->window, content);
        spdlog::info("[chat] Shell approval dialog closed with result {}",
                     dialogResult);
        decision = dialogResult > 0 ? dialogResult : 0;
    }
    if (task) {
        {
            std::lock_guard lock(task->state->mutex);
            task->state->decision = decision;
            task->state->done = true;
        }
        task->state->cv.notify_all();
    }
}

int ChatPage::approveShellCommand(const std::string &command)
{
    auto state = std::make_shared<ShellApprovalState>();
    const Rid window =
        m_window != R_INVALID_ID ? m_window : Rwidget_get_window(m_root);
    spdlog::info("[chat] Requesting shell approval for '{}' (window={})",
                 command, window);
    auto *task = new ShellApprovalTask{window, command, state,
                                       m_mainWindowHidden.load()
                                           ? m_onRestoreWindow
                                           : std::function<void()>{}};
    Rtask_post(&ChatPage::shellApprovalTaskEntry, task);
    std::unique_lock lock(state->mutex);
    if (!state->cv.wait_for(lock, std::chrono::minutes(5),
                            [&] { return state->done; }))
    {
        spdlog::warn("[chat] Shell approval dialog timed out");
        return 0;
    }
    return state->decision;
}

void ChatPage::submitCurrentInput()
{
    auto &tab = activeTab();
    if (tab.busy) {
        return;
    }
    const std::string tabId = tab.id;

    const char *raw = Rtext_editor_get_text(m_input);
    std::string text = raw ? raw : "";
    std::string image = std::move(tab.pendingImageBase64);
    tab.pendingImageBase64.clear();
    updateAttachmentBar();
    const auto firstNonSpace = text.find_first_not_of(" \t\r\n");
    if (firstNonSpace == std::string::npos) {
        if (image.empty()) {
            return;
        }
        text = Rtr("chat.screenshot.default_prompt");
    }
    else {
        const auto lastNonSpace = text.find_last_not_of(" \t\r\n");
        text = text.substr(firstNonSpace, lastNonSpace - firstNonSpace + 1);
    }

    Rtext_editor_set_text(m_input, "");
    tab.draftText.clear();
    if (tab.messages.empty()) {
        m_messageContextPayloads.clear();
        clearChildren(m_messagesBox);
    }
    const std::size_t userMsgIndex = tab.messages.size();
    RuntimeMessage userMessage{"user", text, false, {}, 0, {}};
    if (!image.empty()) {
        userMessage.imagesBase64.push_back(std::move(image));
    }
    tab.messages.push_back(std::move(userMessage));
    appendMessageBubble("user", text, false, {}, 0, userMsgIndex);
    tab.updatedAt = core::currentUnixSeconds();
    saveSessions();
    updateContextIndicator();
    startChatRequestForActiveTab();
}

void ChatPage::startChatRequestForActiveTab()
{
    auto &tab = activeTab();
    if (tab.busy) {
        return;
    }
    const std::string tabId = tab.id;

    const auto config = loadLlmConfig();
    if (config.endpoint.empty() || config.model.empty()) {
        const std::string err = Rtr("chat.error.no_config");
        tab.messages.push_back(RuntimeMessage{"system", err, true, {}, 0, {}});
        appendMessageBubble("system", err, true);
        saveSessions();
        return;
    }

    // Keep systemPrompt untouched for prefix-cache stability. Inject voice
    // mode transition hints once as a hidden prefix stored directly on that
    // user message so subsequent turns keep an identical history prefix.
    const bool inVoiceCallForTab =
        isVoiceCallActive() && (tab.id == m_voiceCallTabId);
    const bool injectVoiceStartHint =
        inVoiceCallForTab && !m_voiceCallStartPromptInjected;
    const bool injectVoiceEndHint =
        !inVoiceCallForTab && tab.pendingVoiceCallEndedPrompt;
    if (injectVoiceStartHint || injectVoiceEndHint) {
        for (auto it = tab.messages.rbegin(); it != tab.messages.rend(); ++it) {
            if (!it->isError && it->role == "user") {
                if (injectVoiceStartHint && it->modelPrefix.empty()) {
                    it->modelPrefix = kVoiceCallStartTurnHint;
                    spdlog::info(
                        "[voice-chat] Attached voice-start prefix to turn");
                }
                else if (injectVoiceEndHint && it->modelPrefix.empty()) {
                    it->modelPrefix = kVoiceCallEndTurnHint;
                    spdlog::info(
                        "[voice-chat] Attached voice-end prefix to turn");
                }
                break;
            }
        }
        saveSessions();
    }
    if (inVoiceCallForTab) {
        m_voiceCallHadTurn = true;
        m_voiceCallStartPromptInjected = true;
    }
    else if (injectVoiceEndHint) {
        tab.pendingVoiceCallEndedPrompt = false;
    }

    bool hasImages = false;
    std::vector<core::ChatMessage> historyCopy;
    for (const auto &message : tab.messages) {
        if (message.isError ||
            (message.role != "user" && message.role != "assistant"))
        {
            continue;
        }
        if (!message.imagesBase64.empty()) {
            hasImages = true;
        }
        std::string content = message.modelPrefix.empty()
                                  ? message.content
                                  : (message.modelPrefix + message.content);
        historyCopy.push_back(core::ChatMessage{
            message.role, std::move(content), message.imagesBase64});
    }
    core::LlmConfig chatConfig = config;
    if (hasImages && chatConfig.systemPrompt.empty()) {
        chatConfig.systemPrompt =
            "You are a helpful AI assistant. The user has attached one or "
            "more screenshots (images) and asks questions about them. Answer "
            "based on the image content accurately, including explanations, "
            "translation, extracting key information, or code analysis. If "
            "the image does not contain enough information, say so clearly.";
    }
    const core::LlmConfig &requestConfig = chatConfig;

    if (auto it = m_workers.find(tabId); it != m_workers.end()) {
        if (it->second.joinable()) {
            it->second.join();
        }
        m_workers.erase(it);
    }

    {
        std::lock_guard lock(m_replyMutex);
        m_liveProgress[tabId] = {};
    }

    appendThinkingCard("");
    Rscroll_box_scroll_to_end(m_scrollBox);

    tab.busy = true;
    setBusy(true);
    core::ChatOptions chatOptions;
    if (m_configStore) {
        chatOptions = core::chatOptionsFromSettings(m_configStore->state());
    }
    auto shellTurnApproval = std::make_shared<std::atomic_bool>(false);
    chatOptions.approveShellCommand =
        [this, shellTurnApproval](const std::string &command) {
            if (shellTurnApproval->load()) {
                return true;
            }
            const int decision = approveShellCommand(command);
            if (decision == 2) {
                shellTurnApproval->store(true);
                return true;
            }
            return decision == 1;
        };

    m_workers[tabId] = std::jthread(
        [this, tabId, requestConfig, history = std::move(historyCopy),
         chatOptions = std::move(chatOptions)](std::stop_token) {
            core::CprHttpClient http;
            auto result = core::chat(
                http, requestConfig, history, m_api.get(),
                [this, tabId](const core::ChatProgressEvent &ev) {
                    std::lock_guard lock(m_replyMutex);
                    auto &progress = m_liveProgress[tabId];
                    if (ev.kind == core::ChatProgressEvent::Kind::ToolCall) {
                        ++progress.toolCount;
                        std::string line = "• ⏳ " + ev.toolName;
                        if (!ev.detail.empty()) {
                            line += " (" + ev.detail + ")";
                        }
                        progress.steps.push_back(std::move(line));
                    }
                    else {
                        const std::string pendingPrefix = "• ⏳ " + ev.toolName;
                        const std::string donePrefix =
                            std::string(ev.ok ? "• ✓ " : "• ✗ ") + ev.toolName;
                        bool updated = false;
                        for (auto it = progress.steps.rbegin();
                             it != progress.steps.rend(); ++it)
                        {
                            if (it->rfind(pendingPrefix, 0) == 0) {
                                *it = donePrefix +
                                      it->substr(pendingPrefix.size());
                                if (!ev.detail.empty()) {
                                    *it += " → " + ev.detail;
                                }
                                updated = true;
                                break;
                            }
                        }
                        if (!updated) {
                            std::string line = donePrefix;
                            if (!ev.detail.empty()) {
                                line += " → " + ev.detail;
                            }
                            progress.steps.push_back(std::move(line));
                        }
                    }
                    progress.dirty = true;
                    Rwake_up();
                },
                chatOptions);

            PendingReply reply;
            reply.tabId = tabId;
            if (result) {
                reply.ok = true;
                reply.configUpdated = result->configUpdated;
                reply.text = std::move(result->text);
                reply.usage = result->usage;
            }
            else {
                reply.ok = false;
                reply.error = std::move(result.error());
            }

            {
                std::lock_guard lock(m_replyMutex);
                m_pendingReplies.push_back(std::move(reply));
            }
            Rwake_up();
        });
}

void ChatPage::pollPendingReplies()
{
    updateScrollBottomButton();
    std::string activeLiveOutline;
    bool updateLiveOutline = false;
    std::vector<PendingReply> replies;
    std::vector<PendingTitle> titles;
    std::unordered_map<std::string, std::pair<std::string, int>> finalOutlines;

    const std::string currentActiveId = activeTab().id;
    {
        std::lock_guard lock(m_replyMutex);
        if (const auto it = m_liveProgress.find(currentActiveId);
            it != m_liveProgress.end() && it->second.dirty)
        {
            activeLiveOutline = joinOutlineLines(it->second.steps);
            it->second.dirty = false;
            updateLiveOutline = true;
        }
        if (!m_pendingReplies.empty()) {
            replies.swap(m_pendingReplies);
            for (const auto &reply : replies) {
                if (auto it = m_liveProgress.find(reply.tabId);
                    it != m_liveProgress.end())
                {
                    finalOutlines.emplace(
                        reply.tabId,
                        std::make_pair(joinOutlineLines(it->second.steps),
                                       it->second.toolCount));
                    m_liveProgress.erase(it);
                }
            }
        }
        if (!m_pendingTitles.empty()) {
            titles.swap(m_pendingTitles);
        }
    }

    bool needSave = false;
    bool needTabBarRebuild = false;

    for (auto &title : titles) {
        if (title.title.empty()) {
            continue;
        }
        if (auto *tab = findOpenTab(title.tabId)) {
            tab->title = title.title;
            tab->titleRequested = true;
            needTabBarRebuild = true;
            needSave = true;
        }
        else if (auto *saved = findSavedSession(title.tabId)) {
            saved->title = title.title;
            needSave = true;
        }
    }

    if (updateLiveOutline && replies.empty() &&
        m_thinkingOutlineLabel != R_INVALID_ID)
    {
        Rlabel_set_text(m_thinkingOutlineLabel, activeLiveOutline.c_str());
        Rscroll_box_scroll_to_end(m_scrollBox);
    }

    bool activeReplyCompleted = false;
    for (auto &reply : replies) {
        std::string finalOutline;
        int finalToolCount = 0;
        if (const auto it = finalOutlines.find(reply.tabId);
            it != finalOutlines.end())
        {
            finalOutline = it->second.first;
            finalToolCount = it->second.second;
        }

        const bool isActive = (reply.tabId == activeTab().id);
        if (isActive && m_thinkingCard != R_INVALID_ID) {
            Rwidget_destroy(m_thinkingCard);
            m_thinkingCard = R_INVALID_ID;
            m_thinkingOutlineLabel = R_INVALID_ID;
        }

        auto *tab = findOpenTab(reply.tabId);
        if (tab) {
            tab->busy = false;
            tab->updatedAt = core::currentUnixSeconds();
            tab->inputTokens += reply.usage.inputTokens;
            tab->outputTokens += reply.usage.outputTokens;
            tab->cachedTokens += reply.usage.cachedTokens;
            if (reply.ok) {
                tab->messages.push_back(RuntimeMessage{"assistant",
                                                       reply.text,
                                                       false,
                                                       finalOutline,
                                                       finalToolCount,
                                                       {}});
                if (isActive) {
                    updateContextIndicator();
                    appendMessageBubble("assistant", reply.text, false,
                                        finalOutline, finalToolCount);
                }
                if (reply.configUpdated) {
                    refreshModelStatus();
                    if (m_onConfigUpdated) {
                        m_onConfigUpdated();
                    }
                }
                if (!tab->titleRequested) {
                    for (const auto &msg : tab->messages) {
                        if (msg.role == "user") {
                            requestConversationTitle(tab->id, loadLlmConfig(),
                                                     msg.content, reply.text);
                            break;
                        }
                    }
                }
                if (m_voiceCallState.load() == VoiceCallState::Thinking &&
                    reply.tabId == m_voiceCallTabId)
                {
                    startVoiceCallTts(m_voiceCallSessionId.load(), reply.text);
                }
            }
            else {
                const char *err = reply.error.c_str();
                const std::string formatted =
                    Rtr_format("chat.error.request", &err, 1);
                tab->messages.push_back(RuntimeMessage{"system",
                                                       formatted,
                                                       true,
                                                       finalOutline,
                                                       finalToolCount,
                                                       {}});
                if (isActive) {
                    updateContextIndicator();
                    appendMessageBubble("system", formatted, true, finalOutline,
                                        finalToolCount);
                }
                if (m_voiceCallState.load() == VoiceCallState::Thinking &&
                    reply.tabId == m_voiceCallTabId)
                {
                    std::lock_guard lock(m_voiceCallMutex);
                    if (m_voiceCallVad) {
                        m_voiceCallVad->reset();
                    }
                    m_voiceCallState.store(VoiceCallState::Listening);
                    updateVoiceCallUi();
                }
            }
            if (isActive) {
                activeReplyCompleted = true;
            }
            needSave = true;
        }
        else if (auto *saved = findSavedSession(reply.tabId)) {
            saved->updatedAt = core::currentUnixSeconds();
            saved->inputTokens += reply.usage.inputTokens;
            saved->outputTokens += reply.usage.outputTokens;
            saved->cachedTokens += reply.usage.cachedTokens;
            if (reply.ok) {
                saved->messages.push_back(
                    core::ChatStoredMessage{"assistant", reply.text, false,
                                            finalOutline, finalToolCount});
            }
            else {
                const char *err = reply.error.c_str();
                saved->messages.push_back(core::ChatStoredMessage{
                    "system", Rtr_format("chat.error.request", &err, 1), true,
                    finalOutline, finalToolCount});
            }
            needSave = true;
        }
    }

    if (needSave) {
        saveSessions();
    }
    if (needTabBarRebuild) {
        rebuildTabBar();
    }
    if (activeReplyCompleted) {
        setBusy(false);
        if (m_input != R_INVALID_ID) {
            Rwidget_focus(m_input);
        }
    }
    if ((needSave || needTabBarRebuild) && m_historyPopup != R_INVALID_ID &&
        Rpopup_is_open(m_historyPopup))
    {
        rebuildHistoryPopup();
    }
}

void ChatPage::toggleVoiceCall()
{
    if (m_voiceCallState.load() == VoiceCallState::Idle) {
        startVoiceCall();
    }
    else {
        stopVoiceCall();
    }
}

void ChatPage::startVoiceCall()
{
    if (m_voiceCallState.load() != VoiceCallState::Idle) {
        return;
    }
    if (m_voiceRecording) {
        toggleVoiceInput();
    }
    const std::uint64_t sessionId = m_voiceCallSessionId.fetch_add(1) + 1;
    m_voiceCallTabId = activeTab().id;
    m_voiceCallHadTurn = false;
    m_voiceCallStartPromptInjected = false;
    activeTab().pendingVoiceCallEndedPrompt = false;

    core::VadConfig vadConfig;
    vadConfig.sampleRate = 16000;
    const auto sileroPath = m_historyPath.parent_path() / "models" /
                            "sherpa-onnx-silero-vad" / "silero_vad.onnx";
    vadConfig.sileroModelPath = sileroPath;
    {
        std::lock_guard lock(m_voiceCallMutex);
        m_voiceCallVad =
            std::make_unique<core::VoiceActivityDetector>(vadConfig);
        m_pendingUtterance.reset();
        m_pendingVoiceCallAsr.reset();
        m_pendingVoiceCallTts.reset();
    }
    if (!m_voiceCallPlayer) {
        m_voiceCallPlayer = std::make_unique<VoicePcmPlayer>();
    }
    m_voiceCallCapture = std::make_unique<core::MiniaudioCapture>();
    const auto err = m_voiceCallCapture->start(
        16000, 1, [this, sessionId](std::span<const std::int16_t> samples) {
            if (m_voiceCallSessionId.load() != sessionId ||
                m_voiceCallState.load() != VoiceCallState::Listening)
            {
                return;
            }
            std::vector<std::vector<std::int16_t>> utterances;
            {
                std::lock_guard lock(m_voiceCallMutex);
                if (!m_voiceCallVad) {
                    return;
                }
                utterances = m_voiceCallVad->acceptSamples(samples);
                if (!utterances.empty() && !m_pendingUtterance) {
                    m_pendingUtterance = std::move(utterances.front());
                }
            }
        });
    if (err) {
        m_voiceCallCapture.reset();
        const std::string msg = err.message();
        const char *arg = msg.c_str();
        appendMessageBubble(
            "system", Rtr_format("chat.voice_call.failed", &arg, 1), true);
        return;
    }

    m_voiceCallState.store(VoiceCallState::Listening);
    if (m_voiceCallTimer == R_INVALID_ID) {
        m_voiceCallTimer = Rtimer_create(
            0.05, R_TRUE,
            [](Rid, void *userData) {
                static_cast<ChatPage *>(userData)->pollVoiceCallTick();
            },
            this);
    }
    updateVoiceCallUi();
}

void ChatPage::stopVoiceCall()
{
    m_voiceCallSessionId.fetch_add(1);
    m_voiceCallState.store(VoiceCallState::Idle);
    if (m_voiceCallTimer != R_INVALID_ID) {
        Rtimer_destroy(m_voiceCallTimer);
        m_voiceCallTimer = R_INVALID_ID;
    }
    if (m_voiceCallCapture) {
        m_voiceCallCapture->stop();
        m_voiceCallCapture.reset();
    }
    if (m_voiceCallPlayer) {
        m_voiceCallPlayer->stop();
    }
    if (m_voiceCallAsrWorker.joinable()) {
        m_voiceCallAsrWorker.request_stop();
        m_voiceCallAsrWorker.join();
    }
    if (m_voiceCallTtsWorker.joinable()) {
        m_voiceCallTtsWorker.request_stop();
        m_voiceCallTtsWorker.join();
    }
    {
        std::lock_guard lock(m_voiceCallMutex);
        m_voiceCallVad.reset();
        m_pendingUtterance.reset();
        m_pendingVoiceCallAsr.reset();
        m_pendingVoiceCallTts.reset();
    }
    if (m_voiceCallHadTurn && !m_voiceCallTabId.empty()) {
        if (auto *tab = findOpenTab(m_voiceCallTabId)) {
            tab->pendingVoiceCallEndedPrompt = true;
        }
    }
    m_voiceCallHadTurn = false;
    m_voiceCallStartPromptInjected = false;
    m_voiceCallTabId.clear();
    updateVoiceCallUi();
}

void ChatPage::interruptVoiceCallPlayback()
{
    const auto state = m_voiceCallState.load();
    if (state != VoiceCallState::Speaking && state != VoiceCallState::Cooldown)
    {
        return;
    }
    m_voiceCallSessionId.fetch_add(1);
    if (m_voiceCallPlayer) {
        m_voiceCallPlayer->stop();
    }
    {
        std::lock_guard lock(m_voiceCallMutex);
        if (m_voiceCallVad) {
            m_voiceCallVad->reset();
        }
        m_pendingVoiceCallTts.reset();
    }
    m_voiceCallState.store(VoiceCallState::Listening);
    updateVoiceCallUi();
}

void ChatPage::handleVoiceCallUtterance(std::uint64_t sessionId,
                                        std::vector<std::int16_t> pcm)
{
    if (m_voiceCallSessionId.load() != sessionId || pcm.empty()) {
        return;
    }
    m_voiceCallState.store(VoiceCallState::Recognizing);
    updateVoiceCallUi();

    if (m_voiceCallAsrWorker.joinable()) {
        m_voiceCallAsrWorker.join();
    }
    m_voiceCallAsrWorker = std::jthread(
        [this, sessionId, samples = std::move(pcm)](std::stop_token) {
            auto res = core::transcribeUtteranceLocal(samples, 16000);
            VoiceCallAsrResult outcome;
            outcome.sessionId = sessionId;
            if (res) {
                outcome.ok = true;
                outcome.text = std::move(*res);
            }
            else {
                outcome.ok = false;
                outcome.error = std::move(res.error());
            }
            {
                std::lock_guard lock(m_voiceCallMutex);
                m_pendingVoiceCallAsr = std::move(outcome);
            }
            Rwake_up();
        });
}

void ChatPage::startVoiceCallTts(std::uint64_t sessionId,
                                 const std::string &text)
{
    const std::string spoken = core::stripMarkdownForSpeech(text);
    if (spoken.empty()) {
        std::lock_guard lock(m_voiceCallMutex);
        if (m_voiceCallVad) {
            m_voiceCallVad->reset();
        }
        m_voiceCallState.store(VoiceCallState::Listening);
        updateVoiceCallUi();
        return;
    }
    m_voiceCallState.store(VoiceCallState::Speaking);
    updateVoiceCallUi();

    if (m_voiceCallTtsWorker.joinable()) {
        m_voiceCallTtsWorker.join();
    }
    m_voiceCallTtsWorker =
        std::jthread([this, sessionId, spoken](std::stop_token) {
            auto res = core::synthesizeSpeechLocal(spoken);
            VoiceCallTtsResult outcome;
            outcome.sessionId = sessionId;
            if (res) {
                outcome.ok = true;
                outcome.wavBytes = std::move(*res);
            }
            else {
                outcome.ok = false;
                outcome.error = std::move(res.error());
            }
            {
                std::lock_guard lock(m_voiceCallMutex);
                m_pendingVoiceCallTts = std::move(outcome);
            }
            Rwake_up();
        });
}

void ChatPage::pollVoiceCallTick()
{
    const auto state = m_voiceCallState.load();
    if (state == VoiceCallState::Idle) {
        return;
    }

    std::optional<std::vector<std::int16_t>> utterance;
    std::optional<VoiceCallAsrResult> asrResult;
    std::optional<VoiceCallTtsResult> ttsResult;
    float level = 0.0f;
    bool userSpeaking = false;
    {
        std::lock_guard lock(m_voiceCallMutex);
        if (m_pendingUtterance) {
            utterance = std::move(m_pendingUtterance);
            m_pendingUtterance.reset();
        }
        if (m_pendingVoiceCallAsr) {
            asrResult = std::move(m_pendingVoiceCallAsr);
            m_pendingVoiceCallAsr.reset();
        }
        if (m_pendingVoiceCallTts) {
            ttsResult = std::move(m_pendingVoiceCallTts);
            m_pendingVoiceCallTts.reset();
        }
        if (m_voiceCallVad) {
            level = m_voiceCallVad->lastLevel();
            userSpeaking = m_voiceCallVad->isSpeaking();
        }
    }

    const std::uint64_t currentSession = m_voiceCallSessionId.load();
    if (state == VoiceCallState::Listening && utterance) {
        handleVoiceCallUtterance(currentSession, std::move(*utterance));
        return;
    }

    if (asrResult && asrResult->sessionId == currentSession) {
        if (!asrResult->ok) {
            const char *arg = asrResult->error.c_str();
            appendMessageBubble(
                "system", Rtr_format("chat.voice_call.failed", &arg, 1), true);
            std::lock_guard lock(m_voiceCallMutex);
            if (m_voiceCallVad) {
                m_voiceCallVad->reset();
            }
            m_voiceCallState.store(VoiceCallState::Listening);
            updateVoiceCallUi();
            return;
        }
        const auto first = asrResult->text.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) {
            std::lock_guard lock(m_voiceCallMutex);
            if (m_voiceCallVad) {
                m_voiceCallVad->reset();
            }
            m_voiceCallState.store(VoiceCallState::Listening);
            updateVoiceCallUi();
            return;
        }
        const auto last = asrResult->text.find_last_not_of(" \t\r\n");
        const std::string text =
            asrResult->text.substr(first, last - first + 1);
        if (activeTab().id != m_voiceCallTabId && findOpenTab(m_voiceCallTabId))
        {
            switchToTab(m_voiceCallTabId);
        }
        auto &tab = activeTab();
        if (tab.busy) {
            m_voiceCallState.store(VoiceCallState::Listening);
            updateVoiceCallUi();
            return;
        }
        if (tab.messages.empty()) {
            m_messageContextPayloads.clear();
            clearChildren(m_messagesBox);
        }
        const std::size_t idx = tab.messages.size();
        tab.messages.push_back(RuntimeMessage{"user", text, false, {}, 0, {}});
        appendMessageBubble("user", text, false, {}, 0, idx);
        tab.updatedAt = core::currentUnixSeconds();
        saveSessions();
        updateContextIndicator();
        m_voiceCallState.store(VoiceCallState::Thinking);
        updateVoiceCallUi();
        startChatRequestForActiveTab();
        return;
    }

    if (ttsResult && ttsResult->sessionId == currentSession &&
        state == VoiceCallState::Speaking)
    {
        if (!ttsResult->ok || ttsResult->wavBytes.empty()) {
            if (!ttsResult->ok) {
                const char *arg = ttsResult->error.c_str();
                appendMessageBubble(
                    "system", Rtr_format("chat.voice_call.failed", &arg, 1),
                    true);
            }
            std::lock_guard lock(m_voiceCallMutex);
            if (m_voiceCallVad) {
                m_voiceCallVad->reset();
            }
            m_voiceCallState.store(VoiceCallState::Listening);
            updateVoiceCallUi();
            return;
        }
        auto played = m_voiceCallPlayer->playWav(ttsResult->wavBytes);
        if (!played) {
            const char *arg = played.error().c_str();
            appendMessageBubble(
                "system", Rtr_format("chat.voice_call.failed", &arg, 1), true);
            std::lock_guard lock(m_voiceCallMutex);
            if (m_voiceCallVad) {
                m_voiceCallVad->reset();
            }
            m_voiceCallState.store(VoiceCallState::Listening);
            updateVoiceCallUi();
            return;
        }
    }

    if (state == VoiceCallState::Speaking && m_voiceCallPlayer &&
        m_voiceCallPlayer->isFinished())
    {
        m_voiceCallPlayer->stop();
        m_voiceCallCooldownUntil =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
        m_voiceCallState.store(VoiceCallState::Cooldown);
        updateVoiceCallUi();
        return;
    }

    if (state == VoiceCallState::Cooldown &&
        std::chrono::steady_clock::now() >= m_voiceCallCooldownUntil)
    {
        std::lock_guard lock(m_voiceCallMutex);
        if (m_voiceCallVad) {
            m_voiceCallVad->reset();
        }
        m_voiceCallState.store(VoiceCallState::Listening);
        updateVoiceCallUi();
        return;
    }

    m_voiceWaveState.phase += 0.22f;
    m_voiceWaveState.level = level;
    if (state == VoiceCallState::Listening) {
        m_voiceWaveState.mode = userSpeaking ? 1 : 0;
        m_voiceCallStatusKey = userSpeaking ? "chat.voice_call.speaking_user"
                                            : "chat.voice_call.listening";
        if (m_voiceCallStatusLabel != R_INVALID_ID) {
            Rlabel_set_text(m_voiceCallStatusLabel,
                            Rtr(m_voiceCallStatusKey.c_str()));
        }
    }
    else if (state == VoiceCallState::Speaking ||
             state == VoiceCallState::Cooldown)
    {
        m_voiceWaveState.mode = 3;
    }
    else {
        m_voiceWaveState.mode = 2;
    }
    float ar = 0.2f, ag = 0.45f, ab = 0.85f, aa = 1.0f;
    Rtheme_get_color(R_COLOR_ACCENT, &ar, &ag, &ab, &aa);
    m_voiceWaveState.r = ar;
    m_voiceWaveState.g = ag;
    m_voiceWaveState.b = ab;
    m_voiceWaveState.a = aa;
    if (m_voiceCallWave != R_INVALID_ID) {
        Rwidget_invalidate(m_voiceCallWave);
    }
    if (m_voiceCallOverlay && m_voiceCallOverlay->isVisible()) {
        m_voiceCallOverlay->update(Rtr(m_voiceCallStatusKey.c_str()),
                                   state == VoiceCallState::Speaking,
                                   m_voiceWaveState);
    }
}

void ChatPage::voiceWavePaintEntry(Rid, RPainter *painter, float width,
                                   float height, void *userData)
{
    auto *state = static_cast<VoiceWaveState *>(userData);
    if (!state) {
        return;
    }
    paintVoiceWave(painter, width, height, *state, 28);
}

bool ChatPage::isVoiceCallActive() const
{
    return m_voiceCallState.load() != VoiceCallState::Idle;
}

void ChatPage::setMainWindowHidden(bool hidden)
{
    if (m_mainWindowHidden.exchange(hidden) == hidden) {
        return;
    }
    syncVoiceCallOverlayVisibility();
}

void ChatPage::setVoiceCallStateCallback(
    std::function<void(bool active)> callback)
{
    m_onVoiceCallStateChanged = std::move(callback);
}

void ChatPage::setRestoreWindowCallback(std::function<void()> callback)
{
    m_onRestoreWindow = std::move(callback);
}

void ChatPage::syncVoiceCallOverlayVisibility()
{
    if (!m_voiceCallOverlay) {
        return;
    }
    const auto state = m_voiceCallState.load();
    const bool showOverlay =
        m_mainWindowHidden.load() && (state != VoiceCallState::Idle);
    if (showOverlay) {
        m_voiceCallOverlay->show();
        m_voiceCallOverlay->update(Rtr(m_voiceCallStatusKey.c_str()),
                                   state == VoiceCallState::Speaking,
                                   m_voiceWaveState);
    }
    else {
        m_voiceCallOverlay->hide();
    }
}

void ChatPage::updateVoiceCallUi()
{
    const auto state = m_voiceCallState.load();
    const bool active = (state != VoiceCallState::Idle);
    if (m_lastNotifiedVoiceCallActive != active) {
        m_lastNotifiedVoiceCallActive = active;
        if (m_onVoiceCallStateChanged) {
            m_onVoiceCallStateChanged(active);
        }
    }
    // Swap the entire bottom composer for the ChatGPT/Gemini-style voice bar.
    if (m_inputBorder != R_INVALID_ID) {
        Rwidget_set_visibility(m_inputBorder, active ? R_COLLAPSED : R_VISIBLE);
    }
    if (m_voiceCallBar != R_INVALID_ID) {
        Rwidget_set_visibility(m_voiceCallBar,
                               active ? R_VISIBLE : R_COLLAPSED);
    }
    if (m_voiceCallIcon != R_INVALID_ID) {
        const Rid texture = (active && m_hangupTexture != R_INVALID_ID)
                                ? m_hangupTexture
                                : m_callTexture;
        if (texture != R_INVALID_ID) {
            Rimage_set_texture(m_voiceCallIcon, texture);
        }
        if (active) {
            Rimage_set_tint_text(m_voiceCallIcon, R_FALSE);
            Rimage_set_tint_color(m_voiceCallIcon, 0.90f, 0.25f, 0.25f, 1.0f);
        }
        else {
            Rimage_set_tint_text(m_voiceCallIcon, R_TRUE);
        }
    }
    if (m_voiceCallButton != R_INVALID_ID) {
        Rwidget_set_tooltip(
            m_voiceCallButton,
            Rtr(active ? "chat.voice_call_stop_tip" : "chat.voice_call_tip"));
    }
    if (m_voiceCallInterruptBtn != R_INVALID_ID) {
        Rwidget_set_visibility(m_voiceCallInterruptBtn,
                               state == VoiceCallState::Speaking ? R_VISIBLE
                                                                 : R_COLLAPSED);
    }
    const char *key = "chat.voice_call.listening";
    switch (state) {
    case VoiceCallState::Recognizing:
        key = "chat.voice_call.recognizing";
        break;
    case VoiceCallState::Thinking:
        key = "chat.voice_call.thinking";
        break;
    case VoiceCallState::Speaking:
    case VoiceCallState::Cooldown:
        key = "chat.voice_call.speaking";
        break;
    default:
        break;
    }
    m_voiceCallStatusKey = key;
    if (m_voiceCallStatusLabel != R_INVALID_ID) {
        Rlabel_set_text(m_voiceCallStatusLabel, Rtr(key));
    }
    syncVoiceCallOverlayVisibility();
}
} // namespace zenny::gui
