#include "chat_page.h"
#include "theme_manager.h"
#include "xml_loader.h"

#include "../core/http_client.h"
#include "../core/recognition_history.h"

#include <spdlog/spdlog.h>

#include <chrono>
#include <cstdint>
#include <utility>

namespace zenny::gui
{
namespace
{
constexpr float kBubbleCornerRadius = 10.0f;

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
} // namespace

ChatPage::ChatPage(std::shared_ptr<core::ConfigStore> configStore,
                   std::filesystem::path historyPath,
                   std::function<void()> onConfigUpdated, Rid window)
    : m_configStore(std::move(configStore)),
      m_historyPath(std::move(historyPath)),
      m_onConfigUpdated(std::move(onConfigUpdated)), m_window(window)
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

    buildUi();
    refreshModelStatus();
    showWelcomeHint();
}

void ChatPage::showWelcomeHint()
{
    appendMessageBubble("assistant", Rtr("chat.welcome"));
}

void ChatPage::refreshLocale()
{
    refreshModelStatus();
    if (!m_busy) {
        Rbutton_set_text(m_sendButton, Rtr("chat.send"));
    }
    if (m_history.empty()) {
        while (Rwidget_get_child_count(m_messagesBox) > 0) {
            Rwidget_destroy(Rwidget_get_child(m_messagesBox, 0));
        }
        showWelcomeHint();
    }
}

ChatPage::~ChatPage()
{
    Raction_unbind("chat.clear");
    Raction_unbind("chat.send");
    Raction_unbind("chat.remove_attachment");
    if (m_worker.joinable()) {
        m_worker.request_stop();
        m_worker.join();
    }
}

void ChatPage::refreshTheme()
{
    styleThemeCard(m_headerBorder);
    styleThemeCard(m_contentBorder);
    styleMutedLabel(m_modelLabel);
}

void ChatPage::buildUi()
{
    m_root = loadXmlWidget("ui/chat_page.xml");
    if (m_root == R_INVALID_ID) {
        m_root = Rwidget_create(R_WIDGET_VBOX);
        return;
    }

    m_headerBorder = Rwidget_find(m_root, "chatHeaderBorder");
    m_contentBorder = Rwidget_find(m_root, "chatContentBorder");
    m_modelLabel = Rwidget_find(m_root, "modelLabel");
    m_clearButton = Rwidget_find(m_root, "clearButton");
    m_scrollBox = Rwidget_find(m_root, "chatScroll");
    m_messagesBox = Rwidget_find(m_root, "messagesBox");
    m_input = Rwidget_find(m_root, "chatInput");
    m_sendButton = Rwidget_find(m_root, "sendButton");
    m_attachmentBar = Rwidget_find(m_root, "attachmentBar");
    m_attachmentLabel = Rwidget_find(m_root, "attachmentLabel");
    m_attachmentRemoveBtn = Rwidget_find(m_root, "attachmentRemoveBtn");
    if (m_attachmentBar != R_INVALID_ID) {
        Rwidget_set_visibility(m_attachmentBar, R_COLLAPSED);
    }

    styleThemeCard(m_headerBorder);
    styleThemeCard(m_contentBorder);
    styleMutedLabel(m_modelLabel);

    Raction_bind(
        "chat.clear",
        [](Rid, const char *, void *userData) {
            static_cast<ChatPage *>(userData)->clearConversation();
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
}

void ChatPage::attachScreenshot(std::string base64Png)
{
    if (base64Png.empty()) {
        return;
    }
    m_pendingImageBase64 = std::move(base64Png);
    updateAttachmentBar();
    if (m_input != R_INVALID_ID) {
        Rwidget_focus(m_input);
    }
}

void ChatPage::removeAttachment()
{
    m_pendingImageBase64.clear();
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
    if (m_pendingImageBase64.empty()) {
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

core::LlmConfig ChatPage::loadLlmConfig() const
{
    if (!m_configStore) {
        return {};
    }
    return core::loadLlmConfig(*m_configStore);
}

void ChatPage::refreshModelStatus()
{
    const auto config = loadLlmConfig();
    if (config.endpoint.empty() || config.model.empty()) {
        Rlabel_set_text(m_modelLabel, Rtr("chat.model.unconfigured"));
        return;
    }
    const char *modelArg = config.model.c_str();
    if (config.apiKey.empty() && !config.managedLocalService) {
        Rlabel_set_text(m_modelLabel,
                        Rtr_format("chat.model.no_key", &modelArg, 1));
        return;
    }
    Rlabel_set_text(m_modelLabel,
                    Rtr_format("chat.model.active", &modelArg, 1));
}

void ChatPage::appendMessageBubble(const std::string &role,
                                   const std::string &text, bool isError,
                                   const std::string &outline)
{
    Rid card = Rwidget_create(R_WIDGET_BORDER);
    Rborder_set_padding(card, 14.0f, 10.0f, 14.0f, 10.0f);
    Rborder_set_corner_radius(card, kBubbleCornerRadius, kBubbleCornerRadius,
                              kBubbleCornerRadius, kBubbleCornerRadius);

    const bool isUser = (role == "user");
    if (isError) {
        Rborder_set_background(card, 0.35f, 0.14f, 0.16f, 0.90f);
        Rborder_set_outline(card, 1.0f, 0.72f, 0.28f, 0.30f, 0.85f);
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

    Rid roleLabel = Rlabel_create(
        Rtr(isUser ? "chat.role.user"
                   : (isError ? "chat.role.system" : "chat.role.assistant")));
    Rlabel_set_text_size(roleLabel, 11.0f);
    styleMutedLabel(roleLabel);
    Rwidget_add_child(contentBox, roleLabel);

    if (!outline.empty()) {
        Rid outlineLabel = Rlabel_create(outline.c_str());
        Rlabel_set_text_size(outlineLabel, 12.0f);
        Rlabel_set_wrap(outlineLabel, R_TRUE);
        Rlabel_set_selectable(outlineLabel, R_TRUE);
        styleMutedLabel(outlineLabel);
        Rwidget_add_child(contentBox, outlineLabel);
        Rslot_set_halign(outlineLabel, R_HALIGN_FILL);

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
    Rwidget_add_child(m_messagesBox, card);
    Rslot_set_halign(card, R_HALIGN_FILL);

    Rscroll_box_scroll_to_end(m_scrollBox);
}

void ChatPage::setBusy(bool busy)
{
    m_busy = busy;
    Rwidget_set_enabled(m_sendButton, busy ? R_FALSE : R_TRUE);
    Rwidget_set_enabled(m_clearButton, busy ? R_FALSE : R_TRUE);
    Rbutton_set_text(m_sendButton, Rtr(busy ? "chat.sending" : "chat.send"));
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
    bool approved = false;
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
        Rid commandLabel = Rlabel_create(task->command.c_str());
        Rlabel_set_wrap(commandLabel, R_TRUE);
        Rlabel_set_selectable(commandLabel, R_TRUE);
        Rwidget_set_max_size(commandLabel, 520.0f, -1.0f);
        Rwidget_add_child(box, commandLabel);

        Rid row = Rwidget_create(R_WIDGET_HBOX);
        Rpanel_set_spacing(row, 8.0f);
        Rid denyButton = Rbutton_create(Rtr("chat.shell_approval.deny"));
        Rbutton_set_clicked_callback(
            denyButton, &ChatPage::shellApprovalButtonEntry,
            reinterpret_cast<void *>(static_cast<std::intptr_t>(2)));
        Rwidget_add_child(row, denyButton);
        Rid allowButton = Rbutton_create(Rtr("chat.shell_approval.allow"));
        Rbutton_set_style(allowButton, R_BUTTON_PRIMARY);
        Rbutton_set_clicked_callback(
            allowButton, &ChatPage::shellApprovalButtonEntry,
            reinterpret_cast<void *>(static_cast<std::intptr_t>(1)));
        Rwidget_add_child(row, allowButton);
        Rwidget_add_child(box, row);
        Rwidget_add_child(content, box);
        const int dialogResult = Rdialog_run(task->window, content);
        spdlog::info("[chat] Shell approval dialog closed with result {}",
                     dialogResult);
        approved = dialogResult == 1;
    }
    if (task) {
        {
            std::lock_guard lock(task->state->mutex);
            task->state->approved = approved;
            task->state->done = true;
        }
        task->state->cv.notify_all();
    }
}

bool ChatPage::approveShellCommand(const std::string &command)
{
    auto state = std::make_shared<ShellApprovalState>();
    const Rid window =
        m_window != R_INVALID_ID ? m_window : Rwidget_get_window(m_root);
    spdlog::info("[chat] Requesting shell approval for '{}' (window={})",
                 command, window);
    auto *task = new ShellApprovalTask{window, command, state};
    Rtask_post(&ChatPage::shellApprovalTaskEntry, task);
    std::unique_lock lock(state->mutex);
    if (!state->cv.wait_for(lock, std::chrono::minutes(5),
                             [&] { return state->done; }))
    {
        spdlog::warn("[chat] Shell approval dialog timed out");
        return false;
    }
    return state->approved;
}

void ChatPage::submitCurrentInput()
{
    if (m_busy) {
        return;
    }

    const char *raw = Rtext_input_get_text(m_input);
    std::string text = raw ? raw : "";
    std::string image = std::move(m_pendingImageBase64);
    m_pendingImageBase64.clear();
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

    Rtext_input_set_text(m_input, "");
    appendMessageBubble("user", text);
    core::ChatMessage userMessage{"user", text};
    if (!image.empty()) {
        userMessage.imagesBase64.push_back(std::move(image));
    }
    m_history.push_back(std::move(userMessage));

    const auto config = loadLlmConfig();
    bool hasImages = false;
    for (const auto &message : m_history) {
        if (!message.imagesBase64.empty()) {
            hasImages = true;
            break;
        }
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
    if (config.endpoint.empty() || config.model.empty()) {
        appendMessageBubble("system", Rtr("chat.error.no_config"), true);
        return;
    }

    if (m_worker.joinable()) {
        m_worker.join();
    }

    {
        std::lock_guard lock(m_replyMutex);
        m_progressSteps.clear();
        m_progressDirty = false;
    }

    // Show thinking indicator + live tool-call outline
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
    m_thinkingOutlineLabel = Rlabel_create("");
    Rlabel_set_text_size(m_thinkingOutlineLabel, 12.0f);
    Rlabel_set_wrap(m_thinkingOutlineLabel, R_TRUE);
    styleMutedLabel(m_thinkingOutlineLabel);
    Rwidget_add_child(thinkingBox, m_thinkingOutlineLabel);
    Rslot_set_halign(m_thinkingOutlineLabel, R_HALIGN_FILL);
    Rwidget_add_child(m_thinkingCard, thinkingBox);
    Rwidget_add_child(m_messagesBox, m_thinkingCard);
    Rslot_set_halign(m_thinkingCard, R_HALIGN_FILL);
    Rscroll_box_scroll_to_end(m_scrollBox);

    setBusy(true);
    auto historyCopy = m_history;
    core::ChatOptions chatOptions;
    if (m_configStore) {
        chatOptions = core::chatOptionsFromSettings(m_configStore->state());
    }
    chatOptions.approveShellCommand = [this](const std::string &command) {
        return approveShellCommand(command);
    };

    m_worker = std::jthread([this, requestConfig,
                             history = std::move(historyCopy),
                             chatOptions = std::move(chatOptions)](
                                std::stop_token) {
        core::CprHttpClient http;
        auto result = core::chat(
            http, requestConfig, history, m_api.get(),
            [this](const core::ChatProgressEvent &ev) {
                std::lock_guard lock(m_replyMutex);
                if (ev.kind == core::ChatProgressEvent::Kind::ToolCall) {
                    std::string line = "• ⏳ " + ev.toolName;
                    if (!ev.detail.empty()) {
                        line += " (" + ev.detail + ")";
                    }
                    m_progressSteps.push_back(std::move(line));
                }
                else {
                    const std::string pendingPrefix = "• ⏳ " + ev.toolName;
                    const std::string donePrefix =
                        std::string(ev.ok ? "• ✓ " : "• ✗ ") + ev.toolName;
                    bool updated = false;
                    for (auto it = m_progressSteps.rbegin();
                         it != m_progressSteps.rend(); ++it)
                    {
                        if (it->rfind(pendingPrefix, 0) == 0) {
                            *it = donePrefix + it->substr(pendingPrefix.size());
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
                        m_progressSteps.push_back(std::move(line));
                    }
                }
                m_progressDirty = true;
                Rwake_up();
            },
            chatOptions);

        PendingReply reply;
        if (result) {
            reply.ok = true;
            reply.configUpdated = result->configUpdated;
            reply.text = std::move(result->text);
        }
        else {
            reply.ok = false;
            reply.error = std::move(result.error());
        }

        {
            std::lock_guard lock(m_replyMutex);
            m_pendingReply = std::move(reply);
        }
        Rwake_up();
    });
}

void ChatPage::pollPendingReplies()
{
    std::string liveOutline;
    bool updateLiveOutline = false;
    std::optional<PendingReply> reply;
    std::string finalOutline;
    {
        std::lock_guard lock(m_replyMutex);
        if (m_progressDirty) {
            liveOutline = joinOutlineLines(m_progressSteps);
            m_progressDirty = false;
            updateLiveOutline = true;
        }
        if (m_pendingReply) {
            reply = std::move(m_pendingReply);
            m_pendingReply.reset();
            finalOutline = joinOutlineLines(m_progressSteps);
            m_progressSteps.clear();
        }
    }

    if (updateLiveOutline && !reply && m_thinkingOutlineLabel != R_INVALID_ID) {
        Rlabel_set_text(m_thinkingOutlineLabel, liveOutline.c_str());
        Rscroll_box_scroll_to_end(m_scrollBox);
    }

    if (!reply) {
        return;
    }

    if (m_thinkingCard != R_INVALID_ID) {
        Rwidget_destroy(m_thinkingCard);
        m_thinkingCard = R_INVALID_ID;
        m_thinkingOutlineLabel = R_INVALID_ID;
    }

    if (reply->ok) {
        m_history.push_back(core::ChatMessage{"assistant", reply->text});
        appendMessageBubble("assistant", reply->text, false, finalOutline);
        if (reply->configUpdated) {
            refreshModelStatus();
            if (m_onConfigUpdated) {
                m_onConfigUpdated();
            }
        }
    }
    else {
        const char *err = reply->error.c_str();
        appendMessageBubble("system", Rtr_format("chat.error.request", &err, 1),
                            true, finalOutline);
    }

    setBusy(false);
    Rwidget_focus(m_input);
}

void ChatPage::clearConversation()
{
    if (m_busy) {
        return;
    }
    m_pendingImageBase64.clear();
    updateAttachmentBar();
    m_history.clear();
    if (m_thinkingCard != R_INVALID_ID) {
        m_thinkingCard = R_INVALID_ID;
        m_thinkingOutlineLabel = R_INVALID_ID;
    }
    while (Rwidget_get_child_count(m_messagesBox) > 0) {
        Rwidget_destroy(Rwidget_get_child(m_messagesBox, 0));
    }
    showWelcomeHint();
}
} // namespace zenny::gui
