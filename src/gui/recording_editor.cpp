#include "recording_editor.h"
#include "window_appearance.h"
#include "xml_loader.h"

#include "../core/http_client.h"
#include "../core/llm_service.h"
#include "../core/screenshot.h"
#include "../core/subtitle_text.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <string_view>
#include <utility>

namespace zenny::gui
{
struct EditorPreviewState
{
    std::mutex mutex;
    std::condition_variable cv;
    RecordingEditor *editor = nullptr;
    std::filesystem::path path;
    double requestedMs = 0.0;
    std::uint64_t generation = 0;
    std::uint64_t session = 0;
    int maxWidth = 1280;
    int maxHeight = 1280;
    bool useGpu = false;
    bool hasRequest = false;
    bool stop = false;
};

namespace
{
constexpr auto kPreviewThrottle = std::chrono::milliseconds(40);

struct PreviewCompletion
{
    std::shared_ptr<EditorPreviewState> state;
    std::uint64_t generation = 0;
    core::VideoPreviewFrame frame;
    bool gpu = false;
    std::string error;
};

std::string formatTime(double ms, bool withMillis)
{
    const long long totalMs =
        std::max<long long>(0, static_cast<long long>(std::llround(ms)));
    const long long hours = totalMs / 3600000;
    const long long minutes = (totalMs / 60000) % 60;
    const long long seconds = (totalMs / 1000) % 60;
    const long long millis = totalMs % 1000;
    char buffer[48]{};
    if (withMillis) {
        std::snprintf(buffer, sizeof(buffer), "%02lld:%02lld:%02lld,%03lld",
                      hours, minutes, seconds, millis);
    }
    else {
        std::snprintf(buffer, sizeof(buffer), "%02lld:%02lld.%03lld", minutes,
                      seconds, millis);
    }
    return buffer;
}

std::string pathToUtf8(const std::filesystem::path &path)
{
    const auto text = path.u8string();
    return {reinterpret_cast<const char *>(text.data()), text.size()};
}

std::size_t utf8SequenceLength(unsigned char first)
{
    if ((first & 0xF8u) == 0xF0u) {
        return 4;
    }
    if ((first & 0xF0u) == 0xE0u) {
        return 3;
    }
    if ((first & 0xE0u) == 0xC0u) {
        return 2;
    }
    return 1;
}

// Wraps subtitle text only when a single line does not fit maxWidth, measured
// with Raven's own font so a line that fits never breaks prematurely.
std::string wrapSubtitleText(const std::string &text, float maxWidth,
                             float fontSize)
{
    if (text.empty()) {
        return {};
    }
    float fullWidth = 0.0f;
    Rfont_measure_text(R_INVALID_ID, fontSize, text.c_str(), &fullWidth,
                       nullptr);
    if (fullWidth <= maxWidth) {
        return text;
    }
    std::string wrapped;
    std::string line;
    for (std::size_t i = 0; i < text.size();) {
        const auto first = static_cast<unsigned char>(text[i]);
        const std::size_t length =
            std::min(utf8SequenceLength(first), text.size() - i);
        const std::string codepoint = text.substr(i, length);
        i += length;
        if (codepoint == "\n") {
            wrapped += line;
            wrapped += '\n';
            line.clear();
            continue;
        }
        const std::string candidate = line + codepoint;
        float candidateWidth = 0.0f;
        Rfont_measure_text(R_INVALID_ID, fontSize, candidate.c_str(),
                           &candidateWidth, nullptr);
        if (line.empty() || candidateWidth <= maxWidth) {
            line = candidate;
            continue;
        }
        const auto lastSpace = line.find_last_of(' ');
        if (lastSpace != std::string::npos && lastSpace > 0 && codepoint != " ")
        {
            wrapped += line.substr(0, lastSpace);
            wrapped += '\n';
            line = line.substr(lastSpace + 1) + codepoint;
        }
        else {
            wrapped += line;
            wrapped += '\n';
            line = codepoint == " " ? std::string{} : codepoint;
        }
    }
    wrapped += line;
    return wrapped;
}

struct EditorCompletion
{
    zenny::gui::RecordingEditor *editor = nullptr;
    bool success = false;
    bool subtitleTask = false;
    bool aiFixTask = false;
    std::vector<core::SubtitleCue> cues;
    std::vector<std::string> texts;
    std::string message;
};
} // namespace

RecordingEditor::RecordingEditor(
    std::filesystem::path path,
    std::shared_ptr<core::ServiceSubtitleContext> subtitleContext,
    std::shared_ptr<core::ConfigStore> configStore, bool chinese)
    : m_path(std::move(path)), m_subtitleContext(std::move(subtitleContext)),
      m_configStore(std::move(configStore)), m_chinese(chinese)
{
    m_previewState = std::make_shared<EditorPreviewState>();
    m_previewState->editor = this;
    m_previewWorker =
        std::thread(&RecordingEditor::previewWorkerLoop, this, m_previewState);
    if (!m_path.empty()) {
        loadVideo(m_path);
    }
    else {
        m_status = tr("点击“打开视频”导入已有的视频文件",
                      "Click Open Video to import an existing video");
    }
}

RecordingEditor::~RecordingEditor()
{
    m_audioPreview.stop();
    if (m_previewState) {
        {
            std::lock_guard lock(m_previewState->mutex);
            m_previewState->editor = nullptr;
            m_previewState->stop = true;
            m_previewState->hasRequest = false;
        }
        m_previewState->cv.notify_all();
    }
    if (m_previewWorker.joinable()) {
        m_previewWorker.join();
    }
    m_cancelTasks.store(true);
    if (m_worker.joinable()) {
        m_worker.join();
    }
    destroyPreviewTexture();
    m_vkRenderer.reset();
    if (m_timer != R_INVALID_ID) {
        Rtimer_destroy(m_timer);
        m_timer = R_INVALID_ID;
    }
    if (m_window != R_INVALID_ID) {
        Rwindow_destroy(m_window);
        m_window = R_INVALID_ID;
    }
}

const char *RecordingEditor::tr(const char *zh, const char *en) const
{
    return m_chinese ? zh : en;
}

void RecordingEditor::buildUi()
{
    m_window = loadXmlWindow("ui/recording_editor.xml");
    if (m_window == R_INVALID_ID) {
        return;
    }
    Rwindow_set_title(m_window, tr("Zenny 视频剪辑", "Zenny Video Editor"));
    Rwindow_set_close_callback(m_window, &RecordingEditor::closeEntry, this);

    m_windowSurface = Rwidget_find(m_window, "editorWindowSurface");
    m_headerBorder = Rwidget_find(m_window, "editorHeaderBorder");
    m_headerBar = Rwidget_find(m_window, "editorHeaderBar");
    m_previewViewport = Rwidget_find(m_window, "editorPreview");
    m_subtitleBox = Rwidget_find(m_window, "editorSubtitleBox");
    m_subtitleOverlay = Rwidget_find(m_window, "editorSubtitleOverlay");
    m_fileLabel = Rwidget_find(m_window, "editorFileLabel");
    m_timeLabel = Rwidget_find(m_window, "editorTimeLabel");
    m_clipLabel = Rwidget_find(m_window, "editorClipLabel");
    m_progressLabel = Rwidget_find(m_window, "editorProgressLabel");
    m_timelineWidget = Rwidget_find(m_window, "editorTimeline");
    m_subtitleTextInput = Rwidget_find(m_window, "editorSubtitleText");
    m_subtitleList = Rwidget_find(m_window, "editorSubtitleList");
    m_statusLabel = Rwidget_find(m_window, "editorStatusLabel");
    m_buttons = {
        Rwidget_find(m_window, "editorOpenBtn"),
        Rwidget_find(m_window, "editorRestartBtn"),
        Rwidget_find(m_window, "editorPrevFrameBtn"),
        Rwidget_find(m_window, "editorPlayBtn"),
        Rwidget_find(m_window, "editorNextFrameBtn"),
        Rwidget_find(m_window, "editorSplitBtn"),
        Rwidget_find(m_window, "editorDeleteClipBtn"),
        Rwidget_find(m_window, "editorRestoreClipBtn"),
        Rwidget_find(m_window, "editorBurnBtn"),
        Rwidget_find(m_window, "editorSubtitlesBtn"),
        Rwidget_find(m_window, "editorAiFixSubtitlesBtn"),
        Rwidget_find(m_window, "editorExportSrtBtn"),
        Rwidget_find(m_window, "editorExportBtn"),
        Rwidget_find(m_window, "editorCloseBtn"),
        Rwidget_find(m_window, "editorDeleteCueBtn"),
    };
    for (Rid button : m_buttons) {
        if (button != R_INVALID_ID) {
            Rbutton_set_clicked_callback(
                button,
                [](Rid id, void *userData) {
                    static_cast<RecordingEditor *>(userData)->onButtonClicked(
                        id);
                },
                this);
        }
    }
    if (m_previewViewport != R_INVALID_ID) {
        Rviewport_set_stretch(m_previewViewport, R_STRETCH_FIT);
    }
    if (m_timelineWidget != R_INVALID_ID) {
        Rcustom_set_paint_callback(m_timelineWidget,
                                   &RecordingEditor::timelinePaintEntry, this);
        Rwidget_set_event_callback(m_timelineWidget,
                                   &RecordingEditor::timelineEventEntry, this);
        Rwidget_set_cursor(m_timelineWidget, R_CURSOR_HAND);
    }
    if (m_subtitleList != R_INVALID_ID) {
        Rlist_view_set_selection_changed_callback(
            m_subtitleList, &RecordingEditor::subtitleSelectionEntry, this);
    }
    if (m_subtitleTextInput != R_INVALID_ID) {
        Rtext_input_set_changed_callback(
            m_subtitleTextInput, &RecordingEditor::subtitleTextChangedEntry,
            this);
    }
    if (m_subtitleOverlay != R_INVALID_ID) {
        Rlabel_set_color(m_subtitleOverlay, 1.0f, 1.0f, 1.0f, 1.0f);
        Rlabel_set_wrap(m_subtitleOverlay, R_FALSE);
    }
    if (m_subtitleBox != R_INVALID_ID) {
        Rborder_set_material(m_subtitleBox, R_MATERIAL_SOLID);
        Rborder_set_background(m_subtitleBox, 0.0f, 0.0f, 0.0f, 0.55f);
        Rwidget_set_visibility(m_subtitleBox, R_COLLAPSED);
    }
    setAppWindowIcon(m_window);
    configureMainWindowShape(m_window);
    refreshTheme();
    m_timer = Rtimer_create(0.033, R_TRUE, &RecordingEditor::timerEntry, this);
    refreshControls();
    refreshSubtitleList();
}

void RecordingEditor::show()
{
    if (m_window == R_INVALID_ID) {
        buildUi();
    }
    if (m_window != R_INVALID_ID) {
        Rwindow_show(m_window);
        Rwindow_focus(m_window);
    }
    if (!m_vkRenderer && m_previewViewport != R_INVALID_ID) {
        m_vkRenderer = VideoPreviewRenderer::create(m_previewViewport);
    }
    refreshControls();
    if (m_valid) {
        requestPreview(m_playheadMs);
    }
}

void RecordingEditor::refreshTheme()
{
    if (m_windowSurface != R_INVALID_ID) {
        float r = 0.0f;
        float g = 0.0f;
        float b = 0.0f;
        float a = 1.0f;
        Rtheme_get_color(R_COLOR_WINDOW, &r, &g, &b, &a);
        Rborder_set_material(m_windowSurface, R_MATERIAL_SOLID);
        Rborder_set_background(m_windowSurface, r, g, b, 1.0f);
    }
    if (m_headerBorder != R_INVALID_ID) {
        Rborder_set_material(m_headerBorder, R_MATERIAL_SOLID);
        Rborder_set_background(m_headerBorder, 0.0f, 0.0f, 0.0f, 0.0f);
        Rborder_set_outline(m_headerBorder, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    }
    if (m_headerBar != R_INVALID_ID) {
        Rheader_bar_set_background(m_headerBar, R_FALSE);
    }
    if (m_timelineWidget != R_INVALID_ID) {
        Rwidget_invalidate(m_timelineWidget);
    }
    if (m_subtitleOverlay != R_INVALID_ID) {
        Rlabel_set_color(m_subtitleOverlay, 1.0f, 1.0f, 1.0f, 1.0f);
    }
    if (m_subtitleBox != R_INVALID_ID) {
        Rborder_set_material(m_subtitleBox, R_MATERIAL_SOLID);
        Rborder_set_background(m_subtitleBox, 0.0f, 0.0f, 0.0f, 0.55f);
        Rborder_set_outline(m_subtitleBox, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    }
}

int RecordingEditor::closeEntry(Rid, void *userData)
{
    auto *self = static_cast<RecordingEditor *>(userData);
    if (!self) {
        return R_FALSE;
    }
    if (self->m_busy.load()) {
        self->setStatus(self->tr("正在处理，请稍候...", "Please wait..."),
                        true);
        return R_FALSE;
    }
    self->stopPlayback();
    Rwindow_hide(self->m_window);
    return R_FALSE;
}

void RecordingEditor::timerEntry(Rid, void *userData)
{
    auto *self = static_cast<RecordingEditor *>(userData);
    if (self) {
        self->tick();
    }
}

void RecordingEditor::timelinePaintEntry(Rid, RPainter *painter, float width,
                                         float height, void *userData)
{
    auto *self = static_cast<RecordingEditor *>(userData);
    if (self) {
        self->paintTimeline(painter, width, height);
    }
}

int RecordingEditor::timelineEventEntry(Rid, const REvent *event,
                                        void *userData)
{
    auto *self = static_cast<RecordingEditor *>(userData);
    return self && event ? self->handleTimelineEvent(event) : R_FALSE;
}

void RecordingEditor::subtitleSelectionEntry(Rid, int index, void *userData)
{
    auto *self = static_cast<RecordingEditor *>(userData);
    if (self) {
        self->onSubtitleSelection(index);
    }
}

void RecordingEditor::subtitleTextChangedEntry(Rid, const char *text,
                                               void *userData)
{
    auto *self = static_cast<RecordingEditor *>(userData);
    if (self) {
        self->onSubtitleTextChanged(text);
    }
}

void RecordingEditor::qualityDialogEntry(Rid button, void *userData)
{
    const int result =
        static_cast<int>(reinterpret_cast<std::intptr_t>(userData));
    Rdialog_close(button, result);
}

int RecordingEditor::promptExportQuality()
{
    if (m_window == R_INVALID_ID) {
        return static_cast<int>(core::VideoExportQuality::Standard) + 1;
    }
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
    Rid title = Rlabel_create(Rtr("editor.export_quality_title"));
    Rlabel_set_text_size(title, 15.0f);
    Rwidget_add_child(box, title);
    Rid hint = Rlabel_create(Rtr("editor.export_quality_hint"));
    Rlabel_set_text_size(hint, 12.0f);
    Rlabel_set_wrap(hint, R_TRUE);
    Rwidget_set_max_size(hint, 420.0f, -1.0f);
    Rwidget_add_child(box, hint);
    Rid row = Rwidget_create(R_WIDGET_HBOX);
    Rpanel_set_spacing(row, 8.0f);
    const std::array<const char *, 4> labels = {
        Rtr("editor.quality_compact"), Rtr("editor.quality_standard"),
        Rtr("editor.quality_high"), Rtr("editor.cancel_export")};
    for (int i = 0; i < 4; ++i) {
        Rid button = Rbutton_create(labels[static_cast<std::size_t>(i)]);
        Rbutton_set_clicked_callback(
            button, &RecordingEditor::qualityDialogEntry,
            reinterpret_cast<void *>(static_cast<std::intptr_t>(i + 1)));
        Rwidget_add_child(row, button);
    }
    Rwidget_add_child(box, row);
    Rwidget_add_child(content, box);
    return Rdialog_run(m_window, content);
}

void RecordingEditor::onSubtitleSelection(int index)
{
    if (m_updatingUi) {
        return;
    }
    selectCue(index);
}

void RecordingEditor::onSubtitleTextChanged(const char *text)
{
    if (m_updatingUi || m_busy.load() || m_selectedCue < 0 ||
        m_selectedCue >= static_cast<int>(m_subtitles.size()))
    {
        return;
    }
    m_subtitles[static_cast<std::size_t>(m_selectedCue)].text =
        text ? text : "";
    if (m_subtitleList != R_INVALID_ID) {
        const auto &cue = m_subtitles[static_cast<std::size_t>(m_selectedCue)];
        const std::string display = "[" + formatTime(cue.startMs, false) +
                                    " - " + formatTime(cue.endMs, false) +
                                    "] " +
                                    core::normalizeSubtitleText(cue.text);
        Rlist_view_set_item_text(m_subtitleList, m_selectedCue,
                                 display.c_str());
    }
    updateSubtitleOverlay();
}

void RecordingEditor::updateSubtitleOverlay()
{
    if (m_subtitleOverlay == R_INVALID_ID || m_subtitleBox == R_INVALID_ID) {
        return;
    }
    float previewWidth = 0.0f;
    float previewHeight = 0.0f;
    if (m_previewViewport != R_INVALID_ID) {
        float x = 0.0f;
        float y = 0.0f;
        Rwidget_get_rect(m_previewViewport, &x, &y, &previewWidth,
                         &previewHeight);
    }
    if (previewWidth <= 0.0f || previewHeight <= 0.0f) {
        float x = 0.0f;
        float y = 0.0f;
        float windowWidth = 0.0f;
        float windowHeight = 0.0f;
        if (m_window != R_INVALID_ID) {
            Rwidget_get_rect(m_window, &x, &y, &windowWidth, &windowHeight);
        }
        previewWidth = windowWidth > 0.0f ? windowWidth * 0.7f : 640.0f;
        previewHeight = windowHeight > 0.0f ? windowHeight * 0.4f : 360.0f;
    }
    m_previewLayoutWidth = previewWidth;
    m_previewLayoutHeight = previewHeight;

    std::string active;
    if (m_valid && !m_subtitles.empty()) {
        int activeIndex = -1;
        if (m_selectedCue >= 0 &&
            m_selectedCue < static_cast<int>(m_subtitles.size()))
        {
            const auto &selected =
                m_subtitles[static_cast<std::size_t>(m_selectedCue)];
            if (m_playheadMs >= selected.startMs &&
                m_playheadMs <= selected.endMs)
            {
                activeIndex = m_selectedCue;
            }
        }
        if (activeIndex < 0) {
            for (std::size_t i = 0; i < m_subtitles.size(); ++i) {
                const auto &cue = m_subtitles[i];
                if (m_playheadMs >= cue.startMs && m_playheadMs < cue.endMs) {
                    activeIndex = static_cast<int>(i);
                    break;
                }
            }
        }
        if (activeIndex >= 0) {
            active = core::normalizeSubtitleText(
                m_subtitles[static_cast<std::size_t>(activeIndex)].text);
        }
    }
    if (active.empty() || !m_valid || m_info.width <= 0 || m_info.height <= 0) {
        Rlabel_set_text(m_subtitleOverlay, "");
        Rwidget_set_visibility(m_subtitleBox, R_COLLAPSED);
        return;
    }

    // Match the burned-in subtitle layout: the font size is fixed relative to
    // the output video, and text wraps at 90% of the video width. The preview
    // scales that layout uniformly with the displayed video rectangle, so line
    // breaks never change when the window is resized.
    const float videoWidth = static_cast<float>(m_info.width);
    const float videoHeight = static_cast<float>(m_info.height);
    const float fitScale =
        std::min(previewWidth / videoWidth, previewHeight / videoHeight);
    const float displayWidth = videoWidth * fitScale;
    const float displayHeight = videoHeight * fitScale;
    const float verticalOffset =
        std::max(0.0f, (previewHeight - displayHeight) * 0.5f);
    const float baseFont = std::clamp(videoHeight / 22.0f, 18.0f, 64.0f);
    const float fontSize = std::max(1.0f, baseFont * fitScale);
    const float textMaxWidth = std::max(20.0f, displayWidth * 0.9f);
    const float boxMaxWidth = textMaxWidth + 24.0f;
    const float bottomInset = verticalOffset + displayHeight * 0.04f;

    if (std::abs(boxMaxWidth - m_subtitleMaxWidth) > 0.5f) {
        m_subtitleMaxWidth = boxMaxWidth;
        Rwidget_set_max_size(m_subtitleBox, boxMaxWidth, -1.0f);
        Rwidget_set_max_size(m_subtitleOverlay, textMaxWidth, -1.0f);
    }
    if (std::abs(bottomInset - m_subtitleBottomInset) > 0.5f) {
        m_subtitleBottomInset = bottomInset;
        Rslot_set_padding(m_subtitleBox, 0.0f, 0.0f, 0.0f, bottomInset);
    }
    if (std::abs(fontSize - m_subtitleFontSize) > 0.05f) {
        m_subtitleFontSize = fontSize;
        Rlabel_set_text_size(m_subtitleOverlay, fontSize);
    }
    Rlabel_set_wrap(m_subtitleOverlay, R_FALSE);
    const std::string wrapped =
        wrapSubtitleText(active, textMaxWidth, fontSize);
    Rlabel_set_text(m_subtitleOverlay, wrapped.c_str());
    Rwidget_set_visibility(m_subtitleBox, R_VISIBLE);
}

void RecordingEditor::selectCue(int index)
{
    if (index < 0 || index >= static_cast<int>(m_subtitles.size())) {
        m_selectedCue = -1;
        m_updatingUi = true;
        if (m_subtitleTextInput != R_INVALID_ID) {
            Rtext_input_set_text(m_subtitleTextInput, "");
        }
        if (m_subtitleList != R_INVALID_ID) {
            Rlist_view_set_selected(m_subtitleList, -1);
        }
        m_updatingUi = false;
        refreshControls();
        return;
    }
    stopPlayback();
    m_selectedCue = index;
    updateSubtitleOverlay();
    m_updatingUi = true;
    if (m_subtitleList != R_INVALID_ID) {
        Rlist_view_set_selected(m_subtitleList, index);
        Rlist_view_scroll_to_item(m_subtitleList, index);
    }
    if (m_subtitleTextInput != R_INVALID_ID) {
        Rtext_input_set_text(
            m_subtitleTextInput,
            m_subtitles[static_cast<std::size_t>(index)].text.c_str());
    }
    m_updatingUi = false;
    requestPreview(m_subtitles[static_cast<std::size_t>(index)].startMs);
    refreshControls();
}

void RecordingEditor::refreshSubtitleList()
{
    if (m_subtitleList == R_INVALID_ID) {
        return;
    }
    m_updatingUi = true;
    Rlist_view_clear_items(m_subtitleList);
    for (const auto &cue : m_subtitles) {
        const std::string display = "[" + formatTime(cue.startMs, false) +
                                    " - " + formatTime(cue.endMs, false) +
                                    "] " +
                                    core::normalizeSubtitleText(cue.text);
        Rlist_view_add_item(m_subtitleList, display.c_str());
    }
    if (m_selectedCue >= 0 &&
        m_selectedCue < static_cast<int>(m_subtitles.size()))
    {
        Rlist_view_set_selected(m_subtitleList, m_selectedCue);
        Rlist_view_scroll_to_item(m_subtitleList, m_selectedCue);
        if (m_subtitleTextInput != R_INVALID_ID) {
            Rtext_input_set_text(
                m_subtitleTextInput,
                m_subtitles[static_cast<std::size_t>(m_selectedCue)]
                    .text.c_str());
        }
    }
    else {
        m_selectedCue = -1;
        Rlist_view_set_selected(m_subtitleList, -1);
        if (m_subtitleTextInput != R_INVALID_ID) {
            Rtext_input_set_text(m_subtitleTextInput, "");
        }
    }
    m_updatingUi = false;
    updateSubtitleOverlay();
}

void RecordingEditor::refreshControls()
{
    if (m_window == R_INVALID_ID) {
        return;
    }
    if (m_fileLabel != R_INVALID_ID) {
        if (m_path.empty()) {
            Rlabel_set_text(m_fileLabel, Rtr("editor.no_file"));
        }
        else if (m_valid) {
            const std::string name = pathToUtf8(m_path.filename());
            const std::string width = std::to_string(m_info.width);
            const std::string height = std::to_string(m_info.height);
            const std::string duration = formatTime(m_info.durationMs, false);
            const char *args[4] = {name.c_str(), width.c_str(), height.c_str(),
                                   duration.c_str()};
            Rlabel_set_text(m_fileLabel,
                            Rtr_format("editor.file_info", args, 4));
        }
        else {
            Rlabel_set_text(m_fileLabel, m_error.c_str());
        }
    }
    if (m_timeLabel != R_INVALID_ID) {
        const std::string text = formatTime(m_playheadMs, false) + " / " +
                                 formatTime(m_info.durationMs, false);
        Rlabel_set_text(m_timeLabel, text.c_str());
    }
    updateClipLabel();
    if (m_progressLabel != R_INVALID_ID) {
        if (m_busy.load()) {
            const int percent = static_cast<int>(
                std::clamp(m_busyProgress.load(), 0.0, 1.0) * 100.0);
            const std::string value = std::to_string(percent);
            const char *args[1] = {value.c_str()};
            const char *progressKey = "editor.progress_export";
            if (m_busyTask == BusyTask::Subtitles) {
                progressKey = "editor.progress_subtitles";
            }
            else if (m_busyTask == BusyTask::AiFix) {
                progressKey = "editor.progress_ai_fix";
            }
            Rlabel_set_text(m_progressLabel, Rtr_format(progressKey, args, 1));
        }
        else {
            Rlabel_set_text(m_progressLabel, "");
        }
    }
    if (m_statusLabel != R_INVALID_ID) {
        Rlabel_set_text(m_statusLabel, m_status.c_str());
    }
    const bool busy = m_busy.load();
    const bool hasSelection =
        m_valid && !m_segments.empty() && m_selectedSegment >= 0 &&
        m_selectedSegment < static_cast<int>(m_segments.size());
    const bool selectedDeleted =
        hasSelection &&
        m_segments[static_cast<std::size_t>(m_selectedSegment)].deleted;
    bool canSplit = false;
    if (hasSelection && !selectedDeleted) {
        const auto &selected =
            m_segments[static_cast<std::size_t>(m_selectedSegment)];
        canSplit = m_playheadMs > selected.startMs + 50.0 &&
                   m_playheadMs < selected.endMs - 50.0;
    }
    for (int i = 0; i < BtnCount; ++i) {
        Rid button = m_buttons[static_cast<std::size_t>(i)];
        if (button == R_INVALID_ID) {
            continue;
        }
        bool enabled = !busy;
        if (i != BtnOpen && i != BtnClose) {
            enabled = enabled && m_valid;
        }
        if (i == BtnPlay) {
            enabled = enabled && m_valid && !busy;
        }
        if (i == BtnRestart) {
            enabled = enabled && m_playheadMs > 0.5;
        }
        if (i == BtnPrevFrame) {
            enabled = enabled && m_playheadMs > 0.5;
        }
        if (i == BtnNextFrame) {
            enabled = enabled && m_playheadMs < m_info.durationMs - 0.5;
        }
        if (i == BtnSplit) {
            enabled = enabled && canSplit;
        }
        if (i == BtnSubtitles) {
            enabled = enabled && m_info.hasAudio;
        }
        if (i == BtnDeleteClip) {
            enabled = enabled && hasSelection && !selectedDeleted;
        }
        if (i == BtnRestoreClip) {
            enabled = enabled && selectedDeleted;
        }
        if (i == BtnAiFixSubtitles) {
            enabled = enabled && !m_subtitles.empty();
        }
        if (i == BtnDeleteCue) {
            enabled = enabled && m_selectedCue >= 0 &&
                      m_selectedCue < static_cast<int>(m_subtitles.size());
        }
        Rwidget_set_enabled(button, enabled ? R_TRUE : R_FALSE);
    }
    if (m_buttons[BtnPlay] != R_INVALID_ID) {
        Rbutton_set_text(m_buttons[BtnPlay],
                         Rtr(m_playing ? "editor.pause" : "editor.play"));
        Rwidget_set_tooltip(m_buttons[BtnPlay], Rtr("editor.play_tip"));
    }
    if (m_buttons[BtnBurn] != R_INVALID_ID) {
        Rbutton_set_text(
            m_buttons[BtnBurn],
            Rtr(m_burnSubtitles ? "editor.burn_on" : "editor.burn_off"));
    }
    if (m_buttons[BtnSubtitles] != R_INVALID_ID) {
        Rbutton_set_text(m_buttons[BtnSubtitles],
                         Rtr(busy && m_busyTask == BusyTask::Subtitles
                                 ? "editor.subtitles_busy"
                                 : "editor.subtitles"));
    }
    if (m_buttons[BtnAiFixSubtitles] != R_INVALID_ID) {
        Rbutton_set_text(m_buttons[BtnAiFixSubtitles],
                         Rtr(busy && m_busyTask == BusyTask::AiFix
                                 ? "editor.ai_fixing"
                                 : "editor.ai_fix"));
    }
    if (m_buttons[BtnExportVideo] != R_INVALID_ID) {
        Rbutton_set_text(m_buttons[BtnExportVideo],
                         Rtr(busy && m_busyTask == BusyTask::Export
                                 ? "editor.exporting"
                                 : "editor.export_video"));
    }
    if (m_timelineWidget != R_INVALID_ID) {
        Rwidget_invalidate(m_timelineWidget);
    }
}

void RecordingEditor::updateClipLabel()
{
    if (m_clipLabel == R_INVALID_ID) {
        return;
    }
    if (!m_valid || m_segments.empty()) {
        Rlabel_set_text(m_clipLabel, "");
        return;
    }
    const int index = std::clamp(m_selectedSegment, 0,
                                 static_cast<int>(m_segments.size()) - 1);
    const auto &selected = m_segments[static_cast<std::size_t>(index)];
    const std::string indexText = std::to_string(index + 1);
    const std::string count = std::to_string(m_segments.size());
    const std::string start = formatTime(selected.startMs, false);
    const std::string end = formatTime(selected.endMs, false);
    const char *args[4] = {indexText.c_str(), count.c_str(), start.c_str(),
                           end.c_str()};
    std::string text = Rtr_format("editor.clip_label", args, 4);
    if (selected.deleted) {
        text += tr("  [已删除]", "  [Deleted]");
    }
    Rlabel_set_text(m_clipLabel, text.c_str());
}

void RecordingEditor::tick()
{
    if (m_playing) {
        advancePlayback();
    }
    if (m_busy.load() && m_progressLabel != R_INVALID_ID) {
        const int percent = static_cast<int>(
            std::clamp(m_busyProgress.load(), 0.0, 1.0) * 100.0);
        const std::string value = std::to_string(percent);
        const char *args[1] = {value.c_str()};
        const char *progressKey = "editor.progress_export";
        if (m_busyTask == BusyTask::Subtitles) {
            progressKey = "editor.progress_subtitles";
        }
        else if (m_busyTask == BusyTask::AiFix) {
            progressKey = "editor.progress_ai_fix";
        }
        Rlabel_set_text(m_progressLabel, Rtr_format(progressKey, args, 1));
    }
    if (m_dragMode == 1 && m_valid && m_previewState &&
        std::abs(m_playheadMs - m_lastPreviewRequestedMs) > 0.5)
    {
        requestPreviewThrottled(m_playheadMs);
    }
    if (m_hasPendingGpuFrame) {
        renderPendingGpuFrame();
    }
    if (m_previewViewport != R_INVALID_ID && m_subtitleBox != R_INVALID_ID) {
        float x = 0.0f;
        float y = 0.0f;
        float width = 0.0f;
        float height = 0.0f;
        Rwidget_get_rect(m_previewViewport, &x, &y, &width, &height);
        if (width > 0.0f && height > 0.0f &&
            (std::abs(width - m_previewLayoutWidth) > 1.0f ||
             std::abs(height - m_previewLayoutHeight) > 1.0f))
        {
            updateSubtitleOverlay();
        }
    }
}

void RecordingEditor::setStatus(std::string text, bool error)
{
    m_status = std::move(text);
    m_statusError = error;
    if (m_statusLabel != R_INVALID_ID) {
        Rlabel_set_text(m_statusLabel, m_status.c_str());
    }
}

bool RecordingEditor::loadVideo(const std::filesystem::path &path)
{
    stopPlayback();
    cancelPendingPreview();
    m_previewErrorReported = false;
    m_lastPreviewRequestedMs = -1.0;
    m_path = path;
    m_error.clear();
    m_valid = false;
    m_editor = core::createVideoEditor();
    if (!m_editor) {
        m_error = "video editor is not available";
        setStatus(m_error, true);
        refreshControls();
        return false;
    }
    auto info = m_editor->probe(m_path);
    if (!info) {
        m_error = info.error();
        setStatus(m_error, true);
        destroyPreviewTexture();
        refreshControls();
        return false;
    }
    m_info = *info;
    m_valid = m_info.width > 0 && m_info.height > 0;
    m_playheadMs = 0.0;
    m_segments.clear();
    if (m_valid) {
        m_segments.push_back(
            core::VideoSegment{0.0, std::max(50.0, m_info.durationMs)});
    }
    m_selectedSegment = 0;
    m_audioPreview.setAudio(core::AudioPcm{});
    if (m_valid && m_info.hasAudio) {
        if (auto audio = m_editor->extractAudio(m_path, 48000, 2); audio) {
            m_audioPreview.setAudio(std::move(*audio));
        }
    }
    m_subtitles.clear();
    m_selectedCue = -1;
    m_burnSubtitles = false;
    m_dragMode = 0;
    destroyPreviewTexture();
    updateSubtitleOverlay();
    setStatus(m_valid ? tr("已导入视频", "Video loaded")
                      : tr("无效的视频文件", "Invalid video file"),
              !m_valid);
    refreshSubtitleList();
    refreshControls();
    if (m_valid && m_window != R_INVALID_ID) {
        requestPreview(0.0);
    }
    return m_valid;
}

void RecordingEditor::destroyPreviewTexture()
{
    m_hasPendingGpuFrame = false;
    m_pendingGpuFrame = {};
    if (m_vkRenderer) {
        m_vkRenderer->clear();
    }
    if (m_previewViewport != R_INVALID_ID) {
        Rviewport_set_texture(m_previewViewport, R_INVALID_ID);
    }
    if (m_previewTexture != R_INVALID_ID) {
        Rtexture_destroy(m_previewTexture);
        m_previewTexture = R_INVALID_ID;
    }
    m_previewWidth = 0;
    m_previewHeight = 0;
}

void RecordingEditor::requestPreview(double timeMs)
{
    if (!m_editor || !m_valid || !m_previewState) {
        return;
    }
    timeMs = std::clamp(timeMs, 0.0, m_info.durationMs);
    m_playheadMs = timeMs;
    updateSubtitleOverlay();
    m_lastPreviewRequestedMs = timeMs;
    m_lastPreviewRequest = std::chrono::steady_clock::now();
    int previewWidth = 1280;
    int previewHeight = 1280;
    if (m_previewViewport != R_INVALID_ID) {
        int width = 0;
        int height = 0;
        Rviewport_get_pixel_size(m_previewViewport, &width, &height);
        if (width > 0 && height > 0) {
            previewWidth = width;
            previewHeight = height;
        }
    }
    {
        std::lock_guard lock(m_previewState->mutex);
        m_previewState->requestedMs = timeMs;
        m_previewState->path = m_path;
        m_previewState->maxWidth = previewWidth;
        m_previewState->maxHeight = previewHeight;
        m_previewState->useGpu = m_vkRenderer != nullptr;
        m_previewState->generation++;
        m_previewState->hasRequest = true;
    }
    m_previewState->cv.notify_one();
}

void RecordingEditor::requestPreviewThrottled(double timeMs)
{
    const auto now = std::chrono::steady_clock::now();
    if (m_lastPreviewRequestedMs >= 0.0 &&
        now - m_lastPreviewRequest < kPreviewThrottle)
    {
        return;
    }
    requestPreview(timeMs);
}

void RecordingEditor::cancelPendingPreview()
{
    if (!m_previewState) {
        return;
    }
    std::lock_guard lock(m_previewState->mutex);
    m_previewState->hasRequest = false;
    m_previewState->generation++;
    m_previewState->session++;
}

void RecordingEditor::previewWorkerLoop(
    std::shared_ptr<EditorPreviewState> state)
{
    std::unique_ptr<core::VideoPreview> preview;
    std::uint64_t currentSession = 0;
    int currentWidth = 0;
    int currentHeight = 0;
    while (true) {
        double timeMs = 0.0;
        std::filesystem::path path;
        std::uint64_t generation = 0;
        std::uint64_t session = 0;
        int maxWidth = 1280;
        int maxHeight = 1280;
        bool useGpu = false;
        {
            std::unique_lock lock(state->mutex);
            state->cv.wait(lock,
                           [&] { return state->stop || state->hasRequest; });
            if (state->stop) {
                break;
            }
            timeMs = state->requestedMs;
            path = state->path;
            generation = state->generation;
            session = state->session;
            maxWidth = state->maxWidth;
            maxHeight = state->maxHeight;
            useGpu = state->useGpu;
            state->hasRequest = false;
        }
        std::string error;
        core::VideoPreviewFrame frame;
        if (!preview || session != currentSession) {
            preview.reset();
            auto created = core::createVideoPreview(path, maxWidth, maxHeight);
            if (created) {
                preview = std::move(*created);
                currentSession = session;
                currentWidth = maxWidth;
                currentHeight = maxHeight;
            }
            else {
                error = created.error();
                currentSession = 0;
            }
        }
        if (preview && (currentWidth != maxWidth || currentHeight != maxHeight))
        {
            preview->setOutputSize(maxWidth, maxHeight);
            currentWidth = maxWidth;
            currentHeight = maxHeight;
        }
        if (error.empty()) {
            auto decoded =
                useGpu ? preview->yuvAt(timeMs) : preview->frameAt(timeMs);
            if (decoded) {
                frame = std::move(*decoded);
            }
            else {
                error = decoded.error();
            }
        }
        {
            std::lock_guard lock(state->mutex);
            if (state->stop || generation != state->generation) {
                continue;
            }
        }
        auto *completion = new PreviewCompletion{};
        completion->state = state;
        completion->generation = generation;
        completion->frame = std::move(frame);
        completion->gpu = useGpu;
        completion->error = std::move(error);
        Rtask_post(
            [](void *data) {
                std::unique_ptr<PreviewCompletion> done(
                    static_cast<PreviewCompletion *>(data));
                auto *editor = done->state->editor;
                if (!editor) {
                    return;
                }
                if (!done->error.empty()) {
                    editor->reportPreviewError(std::move(done->error),
                                               done->generation);
                    return;
                }
                editor->applyPreviewFrame(std::move(done->frame), done->gpu,
                                          done->generation);
            },
            completion);
    }
}

void RecordingEditor::applyPreviewFrame(core::VideoPreviewFrame frame, bool gpu,
                                        std::uint64_t generation)
{
    if (!m_previewState || m_previewViewport == R_INVALID_ID) {
        return;
    }
    {
        std::lock_guard lock(m_previewState->mutex);
        if (generation != m_previewState->generation) {
            return;
        }
    }
    if (gpu) {
        if (m_vkRenderer && frame.hasYuv()) {
            if (m_vkRenderer->render(frame)) {
                m_hasPendingGpuFrame = false;
                m_pendingGpuFrame = {};
                return;
            }
            if (m_vkRenderer->available()) {
                m_pendingGpuFrame = std::move(frame);
                m_hasPendingGpuFrame = true;
                return;
            }
        }
        fallbackToCpuPreview();
        return;
    }
    const int width = frame.rgbaWidth;
    const int height = frame.rgbaHeight;
    if (width <= 0 || height <= 0 || frame.rgba.empty()) {
        return;
    }
    if (m_previewTexture != R_INVALID_ID && m_previewWidth == width &&
        m_previewHeight == height)
    {
        Rtexture_update(m_previewTexture, frame.rgba.data(), width, height);
        return;
    }
    if (m_previewTexture != R_INVALID_ID) {
        if (m_previewViewport != R_INVALID_ID) {
            Rviewport_set_texture(m_previewViewport, R_INVALID_ID);
        }
        Rtexture_destroy(m_previewTexture);
        m_previewTexture = R_INVALID_ID;
    }
    m_previewTexture =
        Rtexture_create_from_pixels(frame.rgba.data(), width, height);
    m_previewWidth = width;
    m_previewHeight = height;
    if (m_previewTexture != R_INVALID_ID && m_previewViewport != R_INVALID_ID) {
        Rviewport_set_texture(m_previewViewport, m_previewTexture);
    }
}

bool RecordingEditor::renderPendingGpuFrame()
{
    if (!m_hasPendingGpuFrame || !m_vkRenderer) {
        return false;
    }
    if (m_vkRenderer->render(m_pendingGpuFrame)) {
        m_hasPendingGpuFrame = false;
        m_pendingGpuFrame = {};
        return true;
    }
    if (!m_vkRenderer->available()) {
        fallbackToCpuPreview();
    }
    return false;
}

void RecordingEditor::fallbackToCpuPreview()
{
    m_hasPendingGpuFrame = false;
    m_pendingGpuFrame = {};
    if (m_vkRenderer) {
        m_vkRenderer->clear();
        m_vkRenderer.reset();
    }
    if (m_valid && m_window != R_INVALID_ID) {
        requestPreview(m_playheadMs);
    }
}

void RecordingEditor::reportPreviewError(std::string message,
                                         std::uint64_t generation)
{
    if (!m_previewState) {
        return;
    }
    {
        std::lock_guard lock(m_previewState->mutex);
        if (generation != m_previewState->generation) {
            return;
        }
    }
    if (m_previewErrorReported) {
        return;
    }
    m_previewErrorReported = true;
    setStatus(std::move(message), true);
}

void RecordingEditor::openVideoDialog()
{
    if (m_busy.load()) {
        return;
    }
    const RFileFilter filter{"视频文件 (*.mp4;*.mov;*.m4v;*.avi;*.mkv;*.webm)",
                             "*.mp4;*.mov;*.m4v;*.avi;*.mkv;*.webm"};
    RFileDialogDesc desc{};
    desc.parent = m_window;
    desc.title = tr("选择视频文件", "Open Video File");
    desc.filters = &filter;
    desc.filter_count = 1;
    const char *picked = Rfile_dialog_open(&desc);
    if (!picked || !picked[0]) {
        return;
    }
    loadVideo(std::filesystem::u8path(picked));
}

void RecordingEditor::startSubtitleGeneration()
{
    if (m_busy.load() || !m_valid) {
        return;
    }
    if (!m_info.hasAudio) {
        setStatus(tr("该视频没有音频轨道", "Video has no audio track"), true);
        refreshControls();
        return;
    }
    if (!m_subtitleContext) {
        setStatus(tr("语音识别服务不可用", "Speech service unavailable"), true);
        refreshControls();
        return;
    }
    stopPlayback();
    m_cancelTasks.store(false);
    m_busyProgress.store(0.0);
    m_busy.store(true);
    m_busyTask = BusyTask::Subtitles;
    setStatus(tr("正在识别字幕...", "Generating subtitles..."));
    refreshControls();
    if (m_worker.joinable()) {
        m_worker.join();
    }
    auto context = m_subtitleContext;
    m_worker = std::thread([this, context]() {
        std::vector<core::SubtitleCue> cues;
        std::string error;
        try {
            core::ServiceSubtitleContext::CancelFn cancelled = [this] {
                return m_cancelTasks.load();
            };
            core::ServiceSubtitleContext::ProgressFn progress =
                [this](int done, int total) {
                    m_busyProgress.store(
                        total > 0 ? static_cast<double>(done) / total : 0.0);
                };
            std::function<
                std::expected<std::vector<core::SubtitleCue>, std::string>(
                    const std::filesystem::path &,
                    const core::ServiceSubtitleContext::CancelFn &,
                    const core::ServiceSubtitleContext::ProgressFn &)>
                generate;
            {
                std::lock_guard lock(context->mutex);
                generate = context->generate;
            }
            if (!generate) {
                error = "speech service unavailable";
            }
            else if (auto result = generate(m_path, cancelled, progress);
                     result)
            {
                cues = std::move(*result);
            }
            else {
                error = result.error();
            }
        }
        catch (const std::exception &e) {
            error = e.what();
        }
        auto *completion = new EditorCompletion{};
        completion->editor = this;
        completion->success = error.empty() && !cues.empty();
        completion->subtitleTask = true;
        completion->cues = std::move(cues);
        completion->message = error;
        Rtask_post(
            [](void *data) {
                std::unique_ptr<EditorCompletion> done(
                    static_cast<EditorCompletion *>(data));
                auto *editor = done->editor;
                editor->m_busy.store(false);
                if (!done->success) {
                    editor->setStatus(done->message.empty()
                                          ? editor->tr("未识别到语音内容",
                                                       "No speech recognized")
                                          : done->message,
                                      true);
                    editor->refreshControls();
                    return;
                }
                editor->m_subtitles = std::move(done->cues);
                for (auto &cue : editor->m_subtitles) {
                    cue.text = core::normalizeSubtitleText(std::move(cue.text));
                }
                editor->m_selectedCue = editor->m_subtitles.empty() ? -1 : 0;
                editor->m_busyTask = BusyTask::None;
                editor->setStatus(
                    editor->tr("字幕生成完成", "Subtitles generated"));
                editor->refreshSubtitleList();
                editor->refreshControls();
                if (!editor->m_subtitles.empty()) {
                    editor->selectCue(0);
                }
            },
            completion);
    });
}

void RecordingEditor::startSubtitleAiFix()
{
    if (m_busy.load() || !m_valid) {
        return;
    }
    if (m_subtitles.empty()) {
        setStatus(tr("没有字幕可修正", "No subtitles to fix"), true);
        refreshControls();
        return;
    }
    if (!m_configStore) {
        setStatus(tr("LLM 配置不可用", "LLM configuration unavailable"), true);
        refreshControls();
        return;
    }
    const auto config = core::loadLlmConfig(*m_configStore);
    if (config.endpoint.empty() || config.model.empty()) {
        setStatus(tr("请先在设置中配置 LLM 模型和接口",
                     "Please configure the LLM endpoint and model in Settings"),
                  true);
        refreshControls();
        return;
    }
    std::vector<std::string> texts;
    texts.reserve(m_subtitles.size());
    for (const auto &cue : m_subtitles) {
        texts.push_back(core::normalizeSubtitleText(cue.text));
    }
    stopPlayback();
    m_cancelTasks.store(false);
    m_busyProgress.store(0.0);
    m_busy.store(true);
    m_busyTask = BusyTask::AiFix;
    setStatus(tr("正在用 AI 修正字幕...", "Fixing subtitles with AI..."));
    refreshControls();
    if (m_worker.joinable()) {
        m_worker.join();
    }
    m_worker = std::thread([this, config, texts = std::move(texts)]() {
        std::vector<std::string> corrected;
        std::string error;
        try {
            core::CprHttpClient http;
            auto result = core::correctSubtitles(
                http, config, texts, [this] { return m_cancelTasks.load(); },
                [this](int done, int total) {
                    m_busyProgress.store(
                        total > 0 ? static_cast<double>(done) / total : 0.0);
                });
            if (result) {
                corrected = std::move(*result);
            }
            else {
                error = result.error();
            }
        }
        catch (const std::exception &e) {
            error = e.what();
        }
        auto *completion = new EditorCompletion{};
        completion->editor = this;
        completion->success = error.empty() && corrected.size() == texts.size();
        completion->aiFixTask = true;
        completion->texts = std::move(corrected);
        completion->message = error;
        Rtask_post(
            [](void *data) {
                std::unique_ptr<EditorCompletion> done(
                    static_cast<EditorCompletion *>(data));
                auto *editor = done->editor;
                editor->m_busy.store(false);
                editor->m_busyTask = BusyTask::None;
                if (!done->success) {
                    editor->setStatus(
                        done->message.empty()
                            ? editor->tr("AI 修正失败", "AI fix failed")
                            : done->message,
                        true);
                    editor->refreshControls();
                    return;
                }
                const std::size_t count =
                    std::min(editor->m_subtitles.size(), done->texts.size());
                for (std::size_t i = 0; i < count; ++i) {
                    editor->m_subtitles[i].text =
                        core::normalizeSubtitleText(std::move(done->texts[i]));
                }
                editor->setStatus(
                    editor->tr("AI 字幕修正完成", "Subtitles fixed with AI"));
                editor->refreshSubtitleList();
                editor->refreshControls();
            },
            completion);
    });
}

void RecordingEditor::startExport()
{
    if (m_busy.load() || !m_valid || !m_editor || m_segments.empty()) {
        return;
    }
    double total = 0.0;
    for (const auto &segment : m_segments) {
        if (!segment.deleted) {
            total += segment.endMs - segment.startMs;
        }
    }
    if (total < 50.0) {
        setStatus(tr("没有可导出的片段", "No segments left to export"), true);
        refreshControls();
        return;
    }
    std::filesystem::path output = m_path;
    output.replace_filename(m_path.stem().string() + "_edit" +
                            m_path.extension().string());
    std::error_code ec;
    if (std::filesystem::exists(output, ec)) {
        for (int i = 2; i < 1000; ++i) {
            output.replace_filename(m_path.stem().string() + "_edit_" +
                                    std::to_string(i) +
                                    m_path.extension().string());
            if (!std::filesystem::exists(output, ec)) {
                break;
            }
        }
    }
    stopPlayback();
    const int qualityChoice = promptExportQuality();
    if (qualityChoice <= 0 || qualityChoice > 3) {
        return;
    }
    core::VideoEditOptions options;
    if (qualityChoice == 1) {
        options.quality = core::VideoExportQuality::Compact;
    }
    else if (qualityChoice == 3) {
        options.quality = core::VideoExportQuality::High;
    }
    else {
        options.quality = core::VideoExportQuality::Standard;
    }
    options.segments = m_segments;
    options.burnSubtitles = m_burnSubtitles && !m_subtitles.empty();
    options.subtitles = m_subtitles;
    for (auto &cue : options.subtitles) {
        cue.text = core::normalizeSubtitleText(std::move(cue.text));
    }
    stopPlayback();
    m_cancelTasks.store(false);
    m_busyProgress.store(0.0);
    m_busy.store(true);
    m_busyTask = BusyTask::Export;
    m_lastExportPath = output;
    setStatus(tr("正在导出视频...", "Exporting video..."));
    refreshControls();
    if (m_worker.joinable()) {
        m_worker.join();
    }
    m_worker = std::thread([this, output, options]() {
        std::string error;
        try {
            auto editor = core::createVideoEditor();
            if (!editor) {
                error = "video editor unavailable";
            }
            else {
                auto progressOptions = options;
                progressOptions.onProgress = [this](double value) {
                    m_busyProgress.store(static_cast<double>(value));
                };
                auto result =
                    editor->exportTrimmed(m_path, output, progressOptions);
                if (!result) {
                    error = result.error();
                }
            }
        }
        catch (const std::exception &e) {
            error = e.what();
        }
        auto *completion = new EditorCompletion{};
        completion->editor = this;
        completion->success = error.empty();
        completion->subtitleTask = false;
        completion->message = error;
        Rtask_post(
            [](void *data) {
                std::unique_ptr<EditorCompletion> done(
                    static_cast<EditorCompletion *>(data));
                auto *editor = done->editor;
                editor->m_busy.store(false);
                editor->m_busyTask = BusyTask::None;
                if (!done->success) {
                    editor->setStatus(done->message, true);
                }
                else {
                    editor->setStatus(
                        (editor->m_chinese ? "导出成功：" : "Exported: ") +
                            pathToUtf8(editor->m_lastExportPath),
                        false);
                }
                editor->refreshControls();
            },
            completion);
    });
}

std::vector<core::SubtitleCue> RecordingEditor::editedSubtitles() const
{
    std::vector<core::SubtitleCue> result;
    double offset = 0.0;
    for (const auto &segment : m_segments) {
        if (segment.deleted) {
            continue;
        }
        const double length = segment.endMs - segment.startMs;
        for (const auto &cue : m_subtitles) {
            const double start = std::max(cue.startMs, segment.startMs);
            const double end = std::min(cue.endMs, segment.endMs);
            if (end > start) {
                result.push_back(
                    core::SubtitleCue{offset + (start - segment.startMs),
                                      offset + (end - segment.startMs),
                                      core::normalizeSubtitleText(cue.text)});
            }
        }
        offset += length;
    }
    return result;
}

void RecordingEditor::exportSrt()
{
    const auto cues = editedSubtitles();
    if (cues.empty()) {
        setStatus(tr("没有字幕可导出", "No subtitles to export"), true);
        refreshControls();
        return;
    }
    std::filesystem::path output = m_path;
    output.replace_filename(m_path.stem().string() + ".srt");
    std::ofstream file(output, std::ios::binary | std::ios::trunc);
    if (!file) {
        setStatus(tr("无法写入字幕文件", "Cannot write subtitle file"), true);
        refreshControls();
        return;
    }
    for (std::size_t i = 0; i < cues.size(); ++i) {
        const auto &cue = cues[i];
        file << (i + 1) << "\r\n";
        file << formatTime(cue.startMs, true) << " --> "
             << formatTime(cue.endMs, true) << "\r\n";
        file << cue.text << "\r\n\r\n";
    }
    file.close();
    setStatus((m_chinese ? "字幕已导出：" : "Subtitles saved: ") +
                  pathToUtf8(output),
              false);
    refreshControls();
}

int RecordingEditor::segmentAt(double timeMs) const
{
    for (std::size_t i = 0; i < m_segments.size(); ++i) {
        const bool last = i + 1 == m_segments.size();
        if (timeMs >= m_segments[i].startMs &&
            (timeMs < m_segments[i].endMs ||
             (last && timeMs <= m_segments[i].endMs)))
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void RecordingEditor::onButtonClicked(Rid button)
{
    for (int i = 0; i < BtnCount; ++i) {
        if (m_buttons[static_cast<std::size_t>(i)] != button) {
            continue;
        }
        switch (i) {
        case BtnOpen:
            if (!m_busy.load()) {
                actionOpen();
            }
            break;
        case BtnRestart:
            actionRestart();
            break;
        case BtnPrevFrame:
            actionStepFrame(-1);
            break;
        case BtnPlay:
            actionTogglePlayback();
            break;
        case BtnNextFrame:
            actionStepFrame(1);
            break;
        case BtnSplit:
            actionSplit();
            break;
        case BtnDeleteClip:
            actionDeleteClip();
            break;
        case BtnRestoreClip:
            actionRestoreClip();
            break;
        case BtnBurn:
            actionBurn();
            break;
        case BtnSubtitles:
            actionSubtitles();
            break;
        case BtnAiFixSubtitles:
            actionAiFixSubtitles();
            break;
        case BtnExportSrt:
            actionExportSrt();
            break;
        case BtnExportVideo:
            actionExportVideo();
            break;
        case BtnClose:
            actionClose();
            break;
        case BtnDeleteCue:
            actionDeleteCue();
            break;
        default:
            break;
        }
        return;
    }
}

void RecordingEditor::actionOpen()
{
    stopPlayback();
    openVideoDialog();
}

void RecordingEditor::actionRestart()
{
    if (!m_valid || m_busy.load()) {
        return;
    }
    stopPlayback();
    m_playheadMs = 0.0;
    while (m_playheadMs < m_info.durationMs) {
        const int hit = segmentAt(m_playheadMs);
        if (hit < 0) {
            bool moved = false;
            for (const auto &segment : m_segments) {
                if (segment.endMs > m_playheadMs) {
                    m_playheadMs = segment.startMs;
                    moved = true;
                    break;
                }
            }
            if (!moved) {
                break;
            }
            continue;
        }
        if (!m_segments[static_cast<std::size_t>(hit)].deleted) {
            break;
        }
        m_playheadMs = m_segments[static_cast<std::size_t>(hit)].endMs;
    }
    if (m_playheadMs >= m_info.durationMs) {
        m_playheadMs = 0.0;
    }
    const int hit = segmentAt(m_playheadMs);
    if (hit >= 0) {
        m_selectedSegment = hit;
    }
    onTimelinePlayheadChanged();
    requestPreview(m_playheadMs);
}

void RecordingEditor::actionStepFrame(int direction)
{
    if (!m_valid || m_busy.load() || direction == 0) {
        return;
    }
    stopPlayback();
    const double fps = m_info.fps > 0.0 ? m_info.fps : 25.0;
    const double frameMs = 1000.0 / std::clamp(fps, 1.0, 240.0);
    m_playheadMs =
        std::clamp(m_playheadMs + direction * frameMs, 0.0, m_info.durationMs);
    const int hit = segmentAt(m_playheadMs);
    if (hit >= 0) {
        m_selectedSegment = hit;
    }
    onTimelinePlayheadChanged();
    requestPreview(m_playheadMs);
}

void RecordingEditor::actionTogglePlayback()
{
    if (m_playing) {
        stopPlayback();
    }
    else {
        startPlayback();
    }
}

void RecordingEditor::startPlayback()
{
    if (!m_valid || m_busy.load() || m_playing) {
        return;
    }
    if (m_playheadMs >= m_info.durationMs - 1.0) {
        m_playheadMs = 0.0;
    }
    while (m_playheadMs < m_info.durationMs) {
        int hit = segmentAt(m_playheadMs);
        if (hit < 0) {
            bool moved = false;
            for (const auto &segment : m_segments) {
                if (segment.endMs > m_playheadMs) {
                    m_playheadMs = segment.startMs;
                    moved = true;
                    break;
                }
            }
            if (!moved) {
                break;
            }
            continue;
        }
        if (!m_segments[static_cast<std::size_t>(hit)].deleted) {
            break;
        }
        m_playheadMs = m_segments[static_cast<std::size_t>(hit)].endMs;
    }
    if (m_playheadMs >= m_info.durationMs - 0.5) {
        setStatus(tr("没有可播放的片段", "No clips to play"), true);
        refreshControls();
        return;
    }
    m_playing = true;
    m_playbackLastTick = std::chrono::steady_clock::now();
    m_audioPreview.start(m_playheadMs, m_segments);
    onTimelinePlayheadChanged();
    requestPreview(m_playheadMs);
    refreshControls();
}

void RecordingEditor::stopPlayback()
{
    if (!m_playing) {
        m_audioPreview.stop();
        return;
    }
    m_playing = false;
    m_audioPreview.stop();
    if (m_window != R_INVALID_ID) {
        refreshControls();
    }
}

void RecordingEditor::advancePlayback()
{
    if (!m_valid || m_busy.load()) {
        stopPlayback();
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (m_audioPreview.playing() && !m_audioPreview.finished()) {
        m_playheadMs =
            std::clamp(m_audioPreview.positionMs(), 0.0, m_info.durationMs);
    }
    else {
        const double deltaMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(
                now - m_playbackLastTick)
                .count();
        m_playheadMs += std::clamp(deltaMs, 0.0, 100.0);
    }
    m_playbackLastTick = now;
    while (m_playheadMs < m_info.durationMs) {
        int hit = segmentAt(m_playheadMs);
        if (hit < 0) {
            bool moved = false;
            for (const auto &segment : m_segments) {
                if (segment.endMs > m_playheadMs) {
                    m_playheadMs = segment.startMs;
                    moved = true;
                    break;
                }
            }
            if (!moved) {
                break;
            }
            continue;
        }
        if (!m_segments[static_cast<std::size_t>(hit)].deleted) {
            break;
        }
        m_playheadMs = m_segments[static_cast<std::size_t>(hit)].endMs;
    }
    if (m_playheadMs >= m_info.durationMs) {
        m_playheadMs = m_info.durationMs;
        stopPlayback();
        onTimelinePlayheadChanged();
        requestPreview(m_playheadMs);
        return;
    }
    onTimelinePlayheadChanged();
    requestPreviewThrottled(m_playheadMs);
}

void RecordingEditor::actionSplit()
{
    if (m_busy.load() || !m_valid || m_segments.empty()) {
        return;
    }
    stopPlayback();
    const int index = segmentAt(m_playheadMs);
    if (index >= 0 &&
        m_playheadMs >
            m_segments[static_cast<std::size_t>(index)].startMs + 50.0 &&
        m_playheadMs < m_segments[static_cast<std::size_t>(index)].endMs - 50.0)
    {
        const core::VideoSegment original =
            m_segments[static_cast<std::size_t>(index)];
        m_segments[static_cast<std::size_t>(index)].endMs = m_playheadMs;
        m_segments.insert(
            m_segments.begin() + index + 1,
            core::VideoSegment{m_playheadMs, original.endMs, original.deleted});
        m_selectedSegment = index + 1;
        setStatus(tr("已在播放处分割片段", "Clip split"));
    }
    else {
        setStatus(tr("播放位置必须在片段内部且离边缘超过 50ms",
                     "Playhead must be inside a clip"),
                  true);
    }
    refreshControls();
}

void RecordingEditor::actionDeleteClip()
{
    if (m_busy.load() || !m_valid || m_segments.empty()) {
        return;
    }
    stopPlayback();
    if (m_selectedSegment < 0 ||
        m_selectedSegment >= static_cast<int>(m_segments.size()))
    {
        return;
    }
    auto &segment = m_segments[static_cast<std::size_t>(m_selectedSegment)];
    if (segment.deleted) {
        setStatus(
            tr("选中片段已经标记为删除", "Selected clip is already deleted"),
            true);
    }
    else {
        segment.deleted = true;
        setStatus(tr("已标记选中片段为删除，导出时会跳过该段",
                     "Clip marked as deleted; it will be skipped on export"));
    }
    refreshControls();
}

void RecordingEditor::actionRestoreClip()
{
    if (m_busy.load() || !m_valid || m_segments.empty()) {
        return;
    }
    stopPlayback();
    if (m_selectedSegment < 0 ||
        m_selectedSegment >= static_cast<int>(m_segments.size()))
    {
        return;
    }
    auto &segment = m_segments[static_cast<std::size_t>(m_selectedSegment)];
    if (!segment.deleted) {
        setStatus(tr("选中片段没有被删除", "Selected clip is not deleted"),
                  true);
    }
    else {
        segment.deleted = false;
        setStatus(tr("已取消删除选中片段", "Clip restored"));
    }
    refreshControls();
}

void RecordingEditor::actionBurn()
{
    if (m_busy.load() || !m_valid) {
        return;
    }
    m_burnSubtitles = !m_burnSubtitles;
    refreshControls();
}

void RecordingEditor::actionSubtitles()
{
    startSubtitleGeneration();
}

void RecordingEditor::actionAiFixSubtitles()
{
    startSubtitleAiFix();
}

void RecordingEditor::actionExportSrt()
{
    if (m_busy.load() || !m_valid) {
        return;
    }
    exportSrt();
}

void RecordingEditor::actionExportVideo()
{
    startExport();
}

void RecordingEditor::actionClose()
{
    if (!m_busy.load()) {
        stopPlayback();
        Rwindow_hide(m_window);
    }
}

void RecordingEditor::actionDeleteCue()
{
    if (m_busy.load() || m_selectedCue < 0 ||
        m_selectedCue >= static_cast<int>(m_subtitles.size()))
    {
        return;
    }
    m_subtitles.erase(m_subtitles.begin() + m_selectedCue);
    m_selectedCue =
        m_subtitles.empty()
            ? -1
            : std::min(m_selectedCue, static_cast<int>(m_subtitles.size()) - 1);
    refreshSubtitleList();
    refreshControls();
}

bool RecordingEditor::timelineTimeFromX(float localX, double &timeMs) const
{
    if (!m_valid || m_timelineWidget == R_INVALID_ID) {
        return false;
    }
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    Rwidget_get_rect(m_timelineWidget, &x, &y, &width, &height);
    const float usable = std::max(1.0f, width - 12.0f);
    const double t =
        static_cast<double>(std::clamp((localX - 6.0f) / usable, 0.0f, 1.0f));
    timeMs = t * m_info.durationMs;
    return true;
}

float RecordingEditor::timelineXFromTime(double timeMs, float width) const
{
    const double duration = std::max(1.0, m_info.durationMs);
    return 6.0f + static_cast<float>(std::clamp(timeMs / duration, 0.0, 1.0)) *
                      (width - 12.0f);
}

void RecordingEditor::onTimelinePlayheadChanged()
{
    updateClipLabel();
    updateSubtitleOverlay();
    refreshControls();
}

int RecordingEditor::handleTimelineEvent(const REvent *event)
{
    if (!event || !m_valid || m_busy.load()) {
        return R_FALSE;
    }
    const float localX = event->local_x;
    switch (event->type) {
    case R_EVENT_MOUSE_DOWN: {
        if (event->button != R_MOUSE_LEFT) {
            return R_TRUE;
        }
        double timeMs = 0.0;
        if (!timelineTimeFromX(localX, timeMs)) {
            return R_TRUE;
        }
        stopPlayback();
        const int hit = segmentAt(timeMs);
        if (hit >= 0) {
            m_selectedSegment = hit;
        }
        m_dragMode = 1;
        m_playheadMs = std::clamp(timeMs, 0.0, m_info.durationMs);
        onTimelinePlayheadChanged();
        requestPreview(m_playheadMs);
        return R_TRUE;
    }
    case R_EVENT_MOUSE_MOVE: {
        if (m_dragMode == 0) {
            return R_FALSE;
        }
        double timeMs = 0.0;
        if (!timelineTimeFromX(localX, timeMs)) {
            return R_TRUE;
        }
        m_playheadMs = std::clamp(timeMs, 0.0, m_info.durationMs);
        const int hit = segmentAt(m_playheadMs);
        if (hit >= 0) {
            m_selectedSegment = hit;
        }
        onTimelinePlayheadChanged();
        requestPreviewThrottled(m_playheadMs);
        return R_TRUE;
    }
    case R_EVENT_MOUSE_UP:
        if (m_dragMode != 0) {
            m_dragMode = 0;
            requestPreview(m_playheadMs);
        }
        return R_TRUE;
    default:
        break;
    }
    return R_FALSE;
}

void RecordingEditor::paintTimeline(RPainter *painter, float width,
                                    float height)
{
    auto color = [](RColorRole role, float alphaScale = 1.0f) {
        float r = 0.5f;
        float g = 0.5f;
        float b = 0.5f;
        float a = 1.0f;
        Rtheme_get_color(role, &r, &g, &b, &a);
        return std::array<float, 4>{r, g, b, a * alphaScale};
    };
    const auto track = color(R_COLOR_TRACK);
    const auto border = color(R_COLOR_BORDER, 0.55f);
    const auto accent = color(R_COLOR_ACCENT);
    const auto danger = color(R_COLOR_DANGER);
    const auto text = color(R_COLOR_TEXT);
    Rdraw_rect(painter, 0.0f, 0.0f, width, height, 4.0f, track[0], track[1],
               track[2], track[3]);
    Rdraw_rect_outline(painter, 0.0f, 0.0f, width, height, 4.0f, 1.0f,
                       border[0], border[1], border[2], border[3]);
    if (!m_valid) {
        return;
    }
    const float trackTop = 8.0f;
    const float trackHeight = height - 16.0f;
    for (std::size_t i = 0; i < m_segments.size(); ++i) {
        const auto &segment = m_segments[i];
        const float x0 = timelineXFromTime(segment.startMs, width);
        const float x1 = timelineXFromTime(segment.endMs, width);
        const float segmentWidth = std::max(1.0f, x1 - x0);
        const bool selected = static_cast<int>(i) == m_selectedSegment;
        if (segment.deleted) {
            Rdraw_rect(painter, x0, trackTop, segmentWidth, trackHeight, 3.0f,
                       danger[0], danger[1], danger[2],
                       selected ? 0.42f : 0.2f);
            Rdraw_push_clip_rect(painter, x0, trackTop, segmentWidth,
                                 trackHeight);
            for (float sx = x0 - trackHeight; sx < x1; sx += 10.0f) {
                Rdraw_line(painter, sx, trackTop + trackHeight,
                           sx + trackHeight, trackTop, 1.2f, danger[0],
                           danger[1], danger[2], 0.55f);
            }
            Rdraw_pop_clip_rect(painter);
            Rdraw_rect_outline(painter, x0, trackTop, segmentWidth, trackHeight,
                               3.0f, selected ? 1.8f : 1.0f, danger[0],
                               danger[1], danger[2], selected ? 0.95f : 0.7f);
        }
        else {
            Rdraw_rect(painter, x0, trackTop, segmentWidth, trackHeight, 3.0f,
                       accent[0], accent[1], accent[2],
                       selected ? 0.5f : 0.24f);
            Rdraw_rect_outline(painter, x0, trackTop, segmentWidth, trackHeight,
                               3.0f, selected ? 1.5f : 1.0f, accent[0],
                               accent[1], accent[2], selected ? 0.95f : 0.45f);
        }
    }
    const float playX = timelineXFromTime(m_playheadMs, width);
    Rdraw_rect(painter, playX - 1.0f, 1.0f, 2.0f, height - 2.0f, 1.0f, text[0],
               text[1], text[2], 0.95f);
}
} // namespace zenny::gui
