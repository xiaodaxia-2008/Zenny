#pragma once

#include "../core/application_api.h"
#include "../core/config_store.h"
#include "../core/llm_service.h"
#include "../core/service_runtime.h"

#include <Raven.h>

#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace zenny::gui
{
class ChatPage final
{
public:
    ChatPage(std::shared_ptr<core::ConfigStore> configStore,
             std::filesystem::path historyPath,
             std::function<void()> onConfigUpdated = {},
             Rid window = R_INVALID_ID,
             std::shared_ptr<core::ServiceChatVoiceContext> voiceContext = {});
    ~ChatPage();

    ChatPage(const ChatPage &) = delete;
    ChatPage &operator=(const ChatPage &) = delete;

    Rid rootWidget() const
    {
        return m_root;
    }

    void pollPendingReplies();
    void refreshModelStatus();
    void refreshLocale();
    void refreshTheme();
    // Attaches a base64 PNG screenshot to the next user message.
    void attachScreenshot(std::string base64Png);

private:
    struct PendingReply
    {
        bool ok = false;
        bool configUpdated = false;
        std::string text;
        std::string error;
    };

    void buildUi();
    void showWelcomeHint();
    core::LlmConfig loadLlmConfig() const;
    void submitCurrentInput();
    void removeAttachment();
    void updateAttachmentBar();
    void clearConversation();
    void appendMessageBubble(const std::string &role, const std::string &text,
                             bool isError = false,
                             const std::string &outline = {},
                             int toolCount = 0);
    void setBusy(bool busy);
    int chatInputEvent(const REvent *event);
    void styleChatInput();

    struct ShellApprovalState
    {
        std::mutex mutex;
        std::condition_variable cv;
        bool done = false;
        // 0 = rejected, 1 = allowed once, 2 = allowed for this turn.
        int decision = 0;
    };
    struct ShellApprovalTask
    {
        Rid window = R_INVALID_ID;
        std::string command;
        std::shared_ptr<ShellApprovalState> state;
    };
    static void shellApprovalTaskEntry(void *data);
    static void shellApprovalButtonEntry(Rid button, void *userData);
    int approveShellCommand(const std::string &command);

    struct VoiceTaskResult
    {
        ChatPage *page = nullptr;
        bool starting = false;
        bool ok = false;
        std::string text;
    };
    static void voiceTaskEntry(void *data);
    void toggleVoiceInput();
    void updateVoiceButton();
    void updateContextIndicator();
    void populateReasoningCombo();
    void onReasoningEffortChanged(int index);

    std::shared_ptr<core::ConfigStore> m_configStore;
    std::filesystem::path m_historyPath;
    std::function<void()> m_onConfigUpdated;
    std::unique_ptr<core::ApplicationApi> m_api;
    std::shared_ptr<core::ServiceChatVoiceContext> m_voiceContext;

    Rid m_window = R_INVALID_ID;
    Rid m_root = R_INVALID_ID;
    Rid m_headerBorder = R_INVALID_ID;
    Rid m_contentBorder = R_INVALID_ID;
    Rid m_inputBorder = R_INVALID_ID;
    Rid m_modelLabel = R_INVALID_ID;
    Rid m_clearButton = R_INVALID_ID;
    Rid m_scrollBox = R_INVALID_ID;
    Rid m_messagesBox = R_INVALID_ID;
    Rid m_thinkingCard = R_INVALID_ID;
    Rid m_thinkingOutlineLabel = R_INVALID_ID;
    Rid m_input = R_INVALID_ID;
    Rid m_sendButton = R_INVALID_ID;
    Rid m_voiceButton = R_INVALID_ID;
    Rid m_reasoningCombo = R_INVALID_ID;
    Rid m_contextBar = R_INVALID_ID;
    Rid m_contextLabel = R_INVALID_ID;
    Rid m_attachmentBar = R_INVALID_ID;
    Rid m_attachmentLabel = R_INVALID_ID;
    Rid m_attachmentRemoveBtn = R_INVALID_ID;

    std::string m_pendingImageBase64;
    std::vector<core::ChatMessage> m_history;
    bool m_busy = false;
    bool m_voiceRecording = false;
    bool m_voiceBusy = false;
    std::thread m_voiceWorker;

    std::mutex m_replyMutex;
    std::vector<std::string> m_progressSteps;
    int m_progressToolCount = 0;
    bool m_progressDirty = false;
    std::optional<PendingReply> m_pendingReply;
    std::jthread m_worker;
};
} // namespace zenny::gui
