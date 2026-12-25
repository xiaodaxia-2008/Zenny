#include "chat_page.h"
#include "theme_manager.h"
#include "xml_loader.h"

#include "../core/http_client.h"
#include "../core/recognition_history.h"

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
constexpr std::size_t kContextCapacityBytes = 200000;

constexpr std::array<const char *, 4> kReasoningIds = {"default", "low",
                                                       "medium", "high"};
constexpr std::array<const char *, 4> kReasoningLabelKeys = {
    "chat.reasoning.default", "chat.reasoning.low", "chat.reasoning.medium",
    "chat.reasoning.high"};

constexpr const char *kMicSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M12 2a3 3 0 0 0-3 3v7a3 3 0 0 0 6 0V5a3 3 0 0 0-3-3Z"/><path d="M19 10v2a7 7 0 0 1-14 0v-2"/><line x1="12" x2="12" y1="19" y2="22"/></svg>)";
constexpr const char *kStopSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="currentColor" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><rect x="7" y="7" width="10" height="10" rx="2"/></svg>)";
constexpr const char *kSendSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.5" stroke-linecap="round" stroke-linejoin="round"><path d="M12 19V5"/><path d="m5 12 7-7 7 7"/></svg>)";
constexpr const char *kBusySvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="currentColor"><circle cx="5" cy="12" r="2"/><circle cx="12" cy="12" r="2"/><circle cx="19" cy="12" r="2"/></svg>)";

Rid createSvgTexture(const char *svg)
{
    return Rtexture_create_from_svg(svg, std::strlen(svg), 0.0f);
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
} // namespace

ChatPage::ChatPage(std::shared_ptr<core::ConfigStore> configStore,
                   std::filesystem::path historyPath,
                   std::function<void()> onConfigUpdated, Rid window,
                   std::shared_ptr<core::ServiceChatVoiceContext> voiceContext)
    : m_configStore(std::move(configStore)),
      m_historyPath(std::move(historyPath)),
      m_onConfigUpdated(std::move(onConfigUpdated)),
      m_voiceContext(std::move(voiceContext)), m_window(window)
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
    updateContextIndicator();
    updateVoiceButton();
}

void ChatPage::showWelcomeHint()
{
    appendMessageBubble("assistant", Rtr("chat.welcome"));
}

void ChatPage::refreshLocale()
{
    updateTitleLabel();
    refreshModelStatus();
    if (m_input != R_INVALID_ID) {
        Rtext_editor_set_placeholder(m_input, Rtr("chat.placeholder"));
    }
    populateReasoningCombo();
    updateVoiceButton();
    updateContextIndicator();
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
    Raction_unbind("chat.voice");
    if (m_worker.joinable()) {
        m_worker.request_stop();
        m_worker.join();
    }
    if (m_titleWorker.joinable()) {
        m_titleWorker.request_stop();
        m_titleWorker.join();
    }
    if (m_voiceWorker.joinable()) {
        m_voiceWorker.join();
    }
    for (Rid *texture :
         {&m_micTexture, &m_stopTexture, &m_sendTexture, &m_busyTexture})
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
    styleThemeCard(m_contentBorder);
    styleChatInput();
    updateTitleLabel();
    updateContextIndicator();
}

void ChatPage::buildUi()
{
    m_root = loadXmlWidget("ui/chat_page.xml");
    if (m_root == R_INVALID_ID) {
        m_root = Rwidget_create(R_WIDGET_VBOX);
        return;
    }

    m_headerBorder = Rwidget_find(m_root, "chatHeaderBorder");
    m_titleLabel = Rwidget_find(m_root, "chatTitleLabel");
    m_contentBorder = Rwidget_find(m_root, "chatContentBorder");
    m_inputBorder = Rwidget_find(m_root, "chatInputBorder");
    m_clearButton = Rwidget_find(m_root, "clearButton");
    m_scrollBox = Rwidget_find(m_root, "chatScroll");
    m_messagesBox = Rwidget_find(m_root, "messagesBox");
    m_input = Rwidget_find(m_root, "chatInput");
    m_sendButton = Rwidget_find(m_root, "sendButton");
    m_sendIcon = Rwidget_find(m_root, "sendButtonIcon");
    m_voiceButton = Rwidget_find(m_root, "voiceInputBtn");
    m_voiceIcon = Rwidget_find(m_root, "voiceInputIcon");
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
    m_sendTexture = createSvgTexture(kSendSvg);
    m_busyTexture = createSvgTexture(kBusySvg);
    if (m_voiceIcon != R_INVALID_ID && m_micTexture != R_INVALID_ID) {
        Rimage_set_texture(m_voiceIcon, m_micTexture);
    }
    if (m_sendIcon != R_INVALID_ID && m_sendTexture != R_INVALID_ID) {
        Rimage_set_texture(m_sendIcon, m_sendTexture);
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
    styleThemeCard(m_contentBorder);
    styleChatInput();
    updateTitleLabel();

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
    Raction_bind(
        "chat.voice",
        [](Rid, const char *, void *userData) {
            static_cast<ChatPage *>(userData)->toggleVoiceInput();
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
    for (const auto &message : m_history) {
        bytes += message.content.size();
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
        const std::string percentStr = std::to_string(percent);
        const std::string bytesStr = std::to_string(bytes);
        const std::string capacityStr = std::to_string(kContextCapacityBytes);
        const char *args[3] = {percentStr.c_str(), bytesStr.c_str(),
                               capacityStr.c_str()};
        Rwidget_set_tooltip(m_contextRing,
                            Rtr_format("chat.context_tooltip", args, 3));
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
                                    std::unexpected("voice input "
                                                    "unavailable"));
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
                                    std::unexpected("voice input "
                                                    "unavailable"));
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
                                   const std::string &outline, int toolCount)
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
    Rwidget_add_child(m_messagesBox, card);
    Rslot_set_halign(card, R_HALIGN_FILL);

    Rscroll_box_scroll_to_end(m_scrollBox);
}

void ChatPage::updateTitleLabel()
{
    if (m_titleLabel == R_INVALID_ID) {
        return;
    }
    if (m_conversationTitle.empty()) {
        Rlabel_set_text(m_titleLabel, Rtr("chat.title"));
    }
    else {
        Rlabel_set_text(m_titleLabel, m_conversationTitle.c_str());
    }
}

void ChatPage::requestConversationTitle(const core::LlmConfig &config,
                                        const std::string &userText,
                                        const std::string &assistantReply)
{
    if (m_titleRequested || userText.empty() || config.endpoint.empty() ||
        config.model.empty())
    {
        return;
    }
    m_titleRequested = true;
    const std::uint64_t conversationId = m_conversationId;
    if (m_titleWorker.joinable()) {
        m_titleWorker.request_stop();
        m_titleWorker.join();
    }
    m_titleWorker = std::jthread([this, config, userText, assistantReply,
                                  conversationId](std::stop_token) {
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
            m_pendingTitle = PendingTitle{conversationId, std::move(*result)};
        }
        Rwake_up();
    });
}

void ChatPage::setBusy(bool busy)
{
    m_busy = busy;
    Rwidget_set_enabled(m_sendButton, busy ? R_FALSE : R_TRUE);
    Rwidget_set_enabled(m_clearButton, busy ? R_FALSE : R_TRUE);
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
        Rwidget_set_metric(combo, R_METRIC_CORNER_RADIUS, 16.0f);
        // Hide the accent badge behind the macOS pop-up chevrons so the
        // composer pills match the calm input card style.
        Rwidget_set_color(combo, R_COLOR_ACCENT, 0.0f, 0.0f, 0.0f, 0.0f);
        Rwidget_set_color(combo, R_COLOR_ACCENT_TEXT, tr, tg, tb, ta * 0.6f);
    }
    if (m_voiceButton != R_INVALID_ID) {
        Rwidget_set_metric(m_voiceButton, R_METRIC_CORNER_RADIUS, 18.0f);
    }
    if (m_sendButton != R_INVALID_ID) {
        Rwidget_set_metric(m_sendButton, R_METRIC_CORNER_RADIUS, 12.0f);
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
        Rid hint = Rlabel_create(Rtr("chat.shell_approval.allow_turn_hint"));
        Rlabel_set_text_size(hint, 12.0f);
        Rlabel_set_wrap(hint, R_TRUE);
        styleMutedLabel(hint);
        Rwidget_set_max_size(hint, 520.0f, -1.0f);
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
    auto *task = new ShellApprovalTask{window, command, state};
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
    if (m_busy) {
        return;
    }

    const char *raw = Rtext_editor_get_text(m_input);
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

    Rtext_editor_set_text(m_input, "");
    appendMessageBubble("user", text);
    core::ChatMessage userMessage{"user", text};
    if (!image.empty()) {
        userMessage.imagesBase64.push_back(std::move(image));
    }
    m_history.push_back(std::move(userMessage));
    updateContextIndicator();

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

    m_worker =
        std::jthread([this, requestConfig, history = std::move(historyCopy),
                      chatOptions = std::move(chatOptions)](std::stop_token) {
            core::CprHttpClient http;
            auto result = core::chat(
                http, requestConfig, history, m_api.get(),
                [this](const core::ChatProgressEvent &ev) {
                    std::lock_guard lock(m_replyMutex);
                    if (ev.kind == core::ChatProgressEvent::Kind::ToolCall) {
                        ++m_progressToolCount;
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
    std::optional<PendingTitle> pendingTitle;
    std::string finalOutline;
    int finalToolCount = 0;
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
            finalToolCount = m_progressToolCount;
            m_progressSteps.clear();
            m_progressToolCount = 0;
        }
        if (m_pendingTitle) {
            pendingTitle = std::move(m_pendingTitle);
            m_pendingTitle.reset();
        }
    }

    if (pendingTitle && pendingTitle->conversationId == m_conversationId &&
        !pendingTitle->title.empty())
    {
        m_conversationTitle = std::move(pendingTitle->title);
        updateTitleLabel();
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
        updateContextIndicator();
        appendMessageBubble("assistant", reply->text, false, finalOutline,
                            finalToolCount);
        if (reply->configUpdated) {
            refreshModelStatus();
            if (m_onConfigUpdated) {
                m_onConfigUpdated();
            }
        }
        if (!m_titleRequested) {
            for (const auto &msg : m_history) {
                if (msg.role == "user") {
                    requestConversationTitle(loadLlmConfig(), msg.content,
                                             reply->text);
                    break;
                }
            }
        }
    }
    else {
        const char *err = reply->error.c_str();
        appendMessageBubble("system", Rtr_format("chat.error.request", &err, 1),
                            true, finalOutline, finalToolCount);
    }

    setBusy(false);
    Rwidget_focus(m_input);
}

void ChatPage::clearConversation()
{
    if (m_busy) {
        return;
    }
    ++m_conversationId;
    m_titleRequested = false;
    m_conversationTitle.clear();
    {
        std::lock_guard lock(m_replyMutex);
        m_pendingTitle.reset();
    }
    updateTitleLabel();
    m_pendingImageBase64.clear();
    updateAttachmentBar();
    m_history.clear();
    updateContextIndicator();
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
