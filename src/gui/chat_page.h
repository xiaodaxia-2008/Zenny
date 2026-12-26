#pragma once

#include "../core/application_api.h"
#include "../core/chat_session_store.h"
#include "../core/config_store.h"
#include "../core/llm_service.h"
#include "../core/miniaudio_capture.h"
#include "../core/service_runtime.h"
#include "../core/voice_activity_detector.h"
#include "voice_call_overlay.h"
#include "voice_player.h"

#include <Raven.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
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
    bool isVoiceCallActive() const;
    void stopVoiceCall();
    void setMainWindowHidden(bool hidden);
    void setVoiceCallStateCallback(std::function<void(bool active)> callback);
    void setRestoreWindowCallback(std::function<void()> callback);

private:
    struct RuntimeMessage
    {
        std::string role;
        std::string content;
        bool isError = false;
        std::string outline;
        int toolCount = 0;
        std::vector<std::string> imagesBase64;
        // Hidden prefix prepended only when sending history to the model
        // (keeps UI clean and preserves prefix caching across turns).
        std::string modelPrefix;
    };

    struct ChatTab
    {
        std::string id;
        std::string title;
        std::int64_t createdAt = 0;
        std::int64_t updatedAt = 0;
        std::uint64_t inputTokens = 0;
        std::uint64_t outputTokens = 0;
        std::uint64_t cachedTokens = 0;
        bool titleRequested = false;
        bool busy = false;
        bool pendingVoiceCallEndedPrompt = false;
        std::string draftText;
        std::string pendingImageBase64;
        std::vector<RuntimeMessage> messages;
    };

    struct TabLiveProgress
    {
        std::vector<std::string> steps;
        int toolCount = 0;
        bool dirty = false;
    };

    struct PendingReply
    {
        std::string tabId;
        bool ok = false;
        bool configUpdated = false;
        std::string text;
        std::string error;
        core::ChatUsage usage;
    };

    struct PendingTitle
    {
        std::string tabId;
        std::string title;
    };

    enum class DeferredActionKind
    {
        SwitchTab,
        CloseTab,
        OpenHistorySession,
        DeleteHistorySession,
        CopyMessage,
        RetryMessage,
    };

    struct DeferredActionTask
    {
        ChatPage *page = nullptr;
        std::shared_ptr<std::atomic_bool> alive;
        DeferredActionKind kind = DeferredActionKind::SwitchTab;
        std::string sessionId;
        std::size_t messageIndex = 0;
    };

    struct ButtonActionPayload
    {
        ChatPage *page = nullptr;
        DeferredActionKind kind = DeferredActionKind::SwitchTab;
        std::string sessionId;
        std::size_t messageIndex = 0;
    };

    struct MessageContextPayload
    {
        ChatPage *page = nullptr;
        std::string tabId;
        std::size_t messageIndex = 0;
    };

    static void deferredActionEntry(void *data);
    static void buttonActionCallback(Rid button, void *userData);
    static void menuItemActionCallback(Rid item, void *userData);
    static int userBubbleEventEntry(Rid widget, const REvent *event,
                                    void *userData);

    void buildUi();
    void loadSessionsOnStartup();
    void saveSessions();
    void syncTabToSavedSessions(const ChatTab &tab);
    ChatTab &activeTab();
    const ChatTab &activeTab() const;
    ChatTab *findOpenTab(const std::string &id);
    core::ChatSessionRecord *findSavedSession(const std::string &id);
    void createNewTab();
    void switchToTab(const std::string &id);
    void closeTab(const std::string &id);
    void openOrFocusSession(const std::string &id);
    void deleteSavedSession(const std::string &id);
    void rebuildTabBar();
    void renderActiveTabMessages();
    void showHistoryPopup();
    void rebuildHistoryPopup();
    void styleHistoryPopup();
    void showWelcomeHint();
    core::LlmConfig loadLlmConfig() const;
    void submitCurrentInput();
    void startChatRequestForActiveTab();
    void showUserMessageMenu(const std::string &tabId, std::size_t messageIndex,
                             float x, float y);
    void copyMessageText(const std::string &tabId, std::size_t messageIndex);
    void retryFromMessage(const std::string &tabId, std::size_t messageIndex);
    void removeAttachment();
    void updateAttachmentBar();
    void appendMessageBubble(const std::string &role, const std::string &text,
                             bool isError = false,
                             const std::string &outline = {}, int toolCount = 0,
                             std::size_t messageIndex = std::string::npos);
    void appendThinkingCard(const std::string &outline);
    void setBusy(bool busy);
    void updateScrollBottomButton();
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
        std::function<void()> onRestoreWindow;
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

    struct ContextRingState
    {
        float value = 0.0f;
        float trackR = 0.5f;
        float trackG = 0.5f;
        float trackB = 0.5f;
        float trackA = 0.35f;
        float fillR = 0.2f;
        float fillG = 0.45f;
        float fillB = 0.85f;
        float fillA = 1.0f;
    };

    static void contextRingPaintEntry(Rid widget, RPainter *painter,
                                      float width, float height,
                                      void *userData);
    static void voiceWavePaintEntry(Rid widget, RPainter *painter, float width,
                                    float height, void *userData);
    static void voiceTaskEntry(void *data);
    void toggleVoiceInput();
    void updateVoiceButton();
    void toggleVoiceCall();
    void startVoiceCall();
    void interruptVoiceCallPlayback();
    void pollVoiceCallTick();
    void updateVoiceCallUi();
    void syncVoiceCallOverlayVisibility();
    void handleVoiceCallUtterance(std::uint64_t sessionId,
                                  std::vector<std::int16_t> pcm);
    void startVoiceCallTts(std::uint64_t sessionId, const std::string &text);
    void updateContextIndicator();
    void populateModelCombo();
    void populateReasoningCombo();
    void onModelChanged(int index);
    void onReasoningEffortChanged(int index);
    void applyModelSelection(const std::string &model);
    void requestConversationTitle(const std::string &tabId,
                                  const core::LlmConfig &config,
                                  const std::string &userText,
                                  const std::string &assistantReply);

    std::shared_ptr<core::ConfigStore> m_configStore;
    std::filesystem::path m_historyPath;
    std::filesystem::path m_sessionsPath;
    std::function<void()> m_onConfigUpdated;
    std::unique_ptr<core::ApplicationApi> m_api;
    std::shared_ptr<core::ServiceChatVoiceContext> m_voiceContext;
    std::shared_ptr<std::atomic_bool> m_alive;

    Rid m_window = R_INVALID_ID;
    Rid m_root = R_INVALID_ID;
    Rid m_headerBorder = R_INVALID_ID;
    Rid m_tabsScroll = R_INVALID_ID;
    Rid m_tabsBox = R_INVALID_ID;
    Rid m_contentBorder = R_INVALID_ID;
    Rid m_inputBorder = R_INVALID_ID;
    Rid m_clearButton = R_INVALID_ID;
    Rid m_historyButton = R_INVALID_ID;
    Rid m_historyPopup = R_INVALID_ID;
    Rid m_historyPopupTitle = R_INVALID_ID;
    Rid m_historyPopupList = R_INVALID_ID;
    Rid m_messageMenu = R_INVALID_ID;
    Rid m_scrollBox = R_INVALID_ID;
    Rid m_messagesBox = R_INVALID_ID;
    Rid m_scrollBottomWrap = R_INVALID_ID;
    Rid m_scrollBottomBtn = R_INVALID_ID;
    Rid m_scrollBottomIcon = R_INVALID_ID;
    Rid m_scrollBottomTexture = R_INVALID_ID;
    bool m_scrollBottomVisible = false;
    Rid m_thinkingCard = R_INVALID_ID;
    Rid m_thinkingOutlineLabel = R_INVALID_ID;
    Rid m_input = R_INVALID_ID;
    Rid m_sendButton = R_INVALID_ID;
    Rid m_sendIcon = R_INVALID_ID;
    Rid m_voiceButton = R_INVALID_ID;
    Rid m_voiceIcon = R_INVALID_ID;
    Rid m_voiceCallButton = R_INVALID_ID;
    Rid m_voiceCallIcon = R_INVALID_ID;
    Rid m_voiceCallBar = R_INVALID_ID;
    Rid m_voiceCallStatusLabel = R_INVALID_ID;
    Rid m_voiceCallWave = R_INVALID_ID;
    Rid m_voiceCallInterruptBtn = R_INVALID_ID;
    Rid m_voiceCallEndBtn = R_INVALID_ID;
    Rid m_voiceCallEndIcon = R_INVALID_ID;
    VoiceWaveState m_voiceWaveState;
    Rid m_modelCombo = R_INVALID_ID;
    Rid m_reasoningCombo = R_INVALID_ID;
    Rid m_contextRing = R_INVALID_ID;
    Rid m_micTexture = R_INVALID_ID;
    Rid m_stopTexture = R_INVALID_ID;
    Rid m_callTexture = R_INVALID_ID;
    Rid m_hangupTexture = R_INVALID_ID;
    Rid m_sendTexture = R_INVALID_ID;
    Rid m_busyTexture = R_INVALID_ID;
    ContextRingState m_contextRingState;
    Rid m_attachmentBar = R_INVALID_ID;
    Rid m_attachmentLabel = R_INVALID_ID;
    Rid m_attachmentRemoveBtn = R_INVALID_ID;

    std::vector<core::ChatSessionRecord> m_savedSessions;
    std::vector<ChatTab> m_tabs;
    std::size_t m_activeTabIndex = 0;
    std::vector<std::unique_ptr<ButtonActionPayload>> m_tabActionPayloads;
    std::vector<std::unique_ptr<ButtonActionPayload>> m_historyActionPayloads;
    std::vector<std::unique_ptr<ButtonActionPayload>> m_menuActionPayloads;
    std::vector<std::unique_ptr<MessageContextPayload>>
        m_messageContextPayloads;

    bool m_voiceRecording = false;
    bool m_voiceBusy = false;
    std::thread m_voiceWorker;

    // Bidirectional voice conversation mode (Capture -> VAD -> ASR -> LLM ->
    // TTS)
    enum class VoiceCallState
    {
        Idle,
        Listening,
        Recognizing,
        Thinking,
        Speaking,
        Cooldown,
    };

    struct VoiceCallAsrResult
    {
        std::uint64_t sessionId = 0;
        bool ok = false;
        std::string text;
        std::string error;
        core::ChatUsage usage;
    };

    struct VoiceCallTtsResult
    {
        std::uint64_t sessionId = 0;
        bool ok = false;
        std::vector<std::uint8_t> wavBytes;
        std::string error;
    };

    std::atomic<VoiceCallState> m_voiceCallState{VoiceCallState::Idle};
    std::atomic<std::uint64_t> m_voiceCallSessionId{0};
    std::string m_voiceCallTabId;
    bool m_voiceCallHadTurn = false;
    bool m_voiceCallStartPromptInjected = false;
    std::unique_ptr<core::MiniaudioCapture> m_voiceCallCapture;
    std::unique_ptr<core::VoiceActivityDetector> m_voiceCallVad;
    std::unique_ptr<VoicePcmPlayer> m_voiceCallPlayer;
    Rid m_voiceCallTimer = R_INVALID_ID;
    std::chrono::steady_clock::time_point m_voiceCallCooldownUntil{};
    std::mutex m_voiceCallMutex;
    std::optional<std::vector<std::int16_t>> m_pendingUtterance;
    std::optional<VoiceCallAsrResult> m_pendingVoiceCallAsr;
    std::optional<VoiceCallTtsResult> m_pendingVoiceCallTts;
    std::jthread m_voiceCallAsrWorker;
    std::jthread m_voiceCallTtsWorker;
    std::unique_ptr<VoiceCallOverlay> m_voiceCallOverlay;
    std::atomic_bool m_mainWindowHidden{false};
    bool m_lastNotifiedVoiceCallActive = false;
    std::string m_voiceCallStatusKey = "chat.voice_call.listening";
    std::function<void(bool)> m_onVoiceCallStateChanged;
    std::function<void()> m_onRestoreWindow;

    std::mutex m_replyMutex;
    std::unordered_map<std::string, TabLiveProgress> m_liveProgress;
    std::vector<PendingReply> m_pendingReplies;
    std::vector<PendingTitle> m_pendingTitles;
    std::unordered_map<std::string, std::jthread> m_workers;
    std::unordered_map<std::string, std::jthread> m_titleWorkers;
};
} // namespace zenny::gui
