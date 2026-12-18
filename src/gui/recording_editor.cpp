#include "recording_editor.h"
#include "xml_loader.h"

#include "../core/screenshot.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string_view>
#include <utility>

namespace zenny::gui
{
namespace
{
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

struct EditorCompletion
{
    zenny::gui::RecordingEditor *editor = nullptr;
    bool success = false;
    bool subtitleTask = false;
    std::vector<core::SubtitleCue> cues;
    std::string message;
};
} // namespace

RecordingEditor::RecordingEditor(
    std::filesystem::path path,
    std::shared_ptr<core::ServiceSubtitleContext> subtitleContext, bool chinese)
    : m_path(std::move(path)), m_subtitleContext(std::move(subtitleContext)),
      m_chinese(chinese)
{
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
    m_cancelTasks.store(true);
    if (m_worker.joinable()) {
        m_worker.join();
    }
    destroyPreviewTexture();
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

    m_previewViewport = Rwidget_find(m_window, "editorPreview");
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
        Rwidget_find(m_window, "editorSetStartBtn"),
        Rwidget_find(m_window, "editorSetEndBtn"),
        Rwidget_find(m_window, "editorSplitBtn"),
        Rwidget_find(m_window, "editorDeleteClipBtn"),
        Rwidget_find(m_window, "editorResetBtn"),
        Rwidget_find(m_window, "editorBurnBtn"),
        Rwidget_find(m_window, "editorSubtitlesBtn"),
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
    m_timer = Rtimer_create(0.15, R_TRUE, &RecordingEditor::timerEntry, this);
    refreshControls();
    refreshSubtitleList();
}

void RecordingEditor::show()
{
    if (m_window == R_INVALID_ID) {
        buildUi();
    }
    if (m_valid && m_previewTexture == R_INVALID_ID) {
        requestPreview(m_playheadMs);
    }
    refreshControls();
    if (m_window != R_INVALID_ID) {
        Rwindow_show(m_window);
        Rwindow_focus(m_window);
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
                                    "] " + cue.text;
        Rlist_view_set_item_text(m_subtitleList, m_selectedCue,
                                 display.c_str());
    }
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
    m_selectedCue = index;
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
                                    "] " + cue.text;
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
    if (m_clipLabel != R_INVALID_ID) {
        if (m_valid && !m_segments.empty()) {
            const auto &selected = m_segments[static_cast<std::size_t>(
                std::clamp(m_selectedSegment, 0,
                           static_cast<int>(m_segments.size()) - 1))];
            const std::string index = std::to_string(m_selectedSegment + 1);
            const std::string count = std::to_string(m_segments.size());
            const std::string start = formatTime(selected.startMs, false);
            const std::string end = formatTime(selected.endMs, false);
            const char *args[4] = {index.c_str(), count.c_str(), start.c_str(),
                                   end.c_str()};
            Rlabel_set_text(m_clipLabel,
                            Rtr_format("editor.clip_label", args, 4));
        }
        else {
            Rlabel_set_text(m_clipLabel, "");
        }
    }
    if (m_progressLabel != R_INVALID_ID) {
        if (m_busy.load()) {
            const int percent = static_cast<int>(
                std::clamp(m_busyProgress.load(), 0.0, 1.0) * 100.0);
            const std::string value = std::to_string(percent);
            const char *args[1] = {value.c_str()};
            Rlabel_set_text(m_progressLabel,
                            Rtr_format(m_busyIsSubtitle
                                           ? "editor.progress_subtitles"
                                           : "editor.progress_export",
                                       args, 1));
        }
        else {
            Rlabel_set_text(m_progressLabel, "");
        }
    }
    if (m_statusLabel != R_INVALID_ID) {
        Rlabel_set_text(m_statusLabel, m_status.c_str());
    }
    const bool busy = m_busy.load();
    for (int i = 0; i < BtnCount; ++i) {
        Rid button = m_buttons[static_cast<std::size_t>(i)];
        if (button == R_INVALID_ID) {
            continue;
        }
        bool enabled = !busy;
        if (i != BtnOpen && i != BtnClose) {
            enabled = enabled && m_valid;
        }
        if (i == BtnSubtitles) {
            enabled = enabled && m_info.hasAudio;
        }
        if (i == BtnDeleteCue) {
            enabled = enabled && m_selectedCue >= 0 &&
                      m_selectedCue < static_cast<int>(m_subtitles.size());
        }
        Rwidget_set_enabled(button, enabled ? R_TRUE : R_FALSE);
    }
    if (m_buttons[BtnBurn] != R_INVALID_ID) {
        Rbutton_set_text(
            m_buttons[BtnBurn],
            Rtr(m_burnSubtitles ? "editor.burn_on" : "editor.burn_off"));
    }
    if (m_buttons[BtnSubtitles] != R_INVALID_ID) {
        Rbutton_set_text(m_buttons[BtnSubtitles],
                         Rtr(busy && m_busyIsSubtitle ? "editor.subtitles_busy"
                                                      : "editor.subtitles"));
    }
    if (m_buttons[BtnExportVideo] != R_INVALID_ID) {
        Rbutton_set_text(m_buttons[BtnExportVideo],
                         Rtr(busy && !m_busyIsSubtitle
                                 ? "editor.exporting"
                                 : "editor.export_video"));
    }
    if (m_timelineWidget != R_INVALID_ID) {
        Rwidget_invalidate(m_timelineWidget);
    }
}

void RecordingEditor::tick()
{
    if (m_busy.load() && m_progressLabel != R_INVALID_ID) {
        const int percent = static_cast<int>(
            std::clamp(m_busyProgress.load(), 0.0, 1.0) * 100.0);
        const std::string value = std::to_string(percent);
        const char *args[1] = {value.c_str()};
        Rlabel_set_text(m_progressLabel,
                        Rtr_format(m_busyIsSubtitle
                                       ? "editor.progress_subtitles"
                                       : "editor.progress_export",
                                   args, 1));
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
    m_subtitles.clear();
    m_selectedCue = -1;
    m_burnSubtitles = false;
    m_dragMode = 0;
    destroyPreviewTexture();
    setStatus(m_valid ? tr("已导入视频", "Video loaded")
                      : tr("无效的视频文件", "Invalid video file"),
              !m_valid);
    refreshSubtitleList();
    refreshControls();
    if (m_valid) {
        requestPreview(0.0);
    }
    return m_valid;
}

void RecordingEditor::destroyPreviewTexture()
{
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
    if (!m_editor || !m_valid) {
        return;
    }
    timeMs = std::clamp(timeMs, 0.0, m_info.durationMs);
    m_playheadMs = timeMs;
    auto frame = m_editor->frameAt(m_path, timeMs);
    if (!frame) {
        setStatus(frame.error(), true);
        return;
    }
    const int width = frame->image.width;
    const int height = frame->image.height;
    if (width <= 0 || height <= 0) {
        return;
    }
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(width) * height *
                                   4);
    for (int y = 0; y < height; ++y) {
        const auto *src = frame->image.pixels.data() +
                          static_cast<std::size_t>(y) * frame->image.stride;
        auto *dst = rgba.data() + static_cast<std::size_t>(y) * width * 4;
        for (int x = 0; x < width; ++x) {
            dst[x * 4] = src[x * 4 + 2];
            dst[x * 4 + 1] = src[x * 4 + 1];
            dst[x * 4 + 2] = src[x * 4];
            dst[x * 4 + 3] = 255;
        }
    }
    destroyPreviewTexture();
    m_previewTexture = Rtexture_create_from_pixels(rgba.data(), width, height);
    m_previewWidth = width;
    m_previewHeight = height;
    if (m_previewViewport != R_INVALID_ID) {
        Rviewport_set_texture(m_previewViewport, m_previewTexture);
    }
    refreshControls();
}

void RecordingEditor::openVideoDialog()
{
    if (m_busy.load()) {
        return;
    }
    auto picked =
        core::openVideoFileDialog(tr("选择视频文件", "Open Video File"));
    if (!picked) {
        setStatus(picked.error(), true);
        return;
    }
    if (!picked->has_value()) {
        return;
    }
    loadVideo(**picked);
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
    m_cancelTasks.store(false);
    m_busyProgress.store(0.0);
    m_busy.store(true);
    m_busyIsSubtitle = true;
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
                editor->m_selectedCue = editor->m_subtitles.empty() ? -1 : 0;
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

void RecordingEditor::startExport()
{
    if (m_busy.load() || !m_valid || !m_editor || m_segments.empty()) {
        return;
    }
    double total = 0.0;
    for (const auto &segment : m_segments) {
        total += segment.endMs - segment.startMs;
    }
    if (total < 50.0) {
        setStatus(tr("裁剪范围太小", "Trim range is too small"), true);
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
    core::VideoEditOptions options;
    options.segments = m_segments;
    options.burnSubtitles = m_burnSubtitles && !m_subtitles.empty();
    options.subtitles = m_subtitles;
    m_cancelTasks.store(false);
    m_busyProgress.store(0.0);
    m_busy.store(true);
    m_busyIsSubtitle = false;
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
        const double length = segment.endMs - segment.startMs;
        for (const auto &cue : m_subtitles) {
            const double start = std::max(cue.startMs, segment.startMs);
            const double end = std::min(cue.endMs, segment.endMs);
            if (end > start) {
                result.push_back(core::SubtitleCue{
                    offset + (start - segment.startMs),
                    offset + (end - segment.startMs), cue.text});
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
        if (timeMs >= m_segments[i].startMs && timeMs < m_segments[i].endMs) {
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
        case BtnSetStart:
            actionSetStart();
            break;
        case BtnSetEnd:
            actionSetEnd();
            break;
        case BtnSplit:
            actionSplit();
            break;
        case BtnDeleteClip:
            actionDeleteClip();
            break;
        case BtnReset:
            actionReset();
            break;
        case BtnBurn:
            actionBurn();
            break;
        case BtnSubtitles:
            actionSubtitles();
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
    openVideoDialog();
}

void RecordingEditor::actionSetStart()
{
    if (m_busy.load() || !m_valid || m_segments.empty()) {
        return;
    }
    auto &segment = m_segments[static_cast<std::size_t>(m_selectedSegment)];
    if (m_playheadMs > segment.startMs + 50.0 && m_playheadMs < segment.endMs) {
        segment.startMs = m_playheadMs;
        setStatus(tr("已设置片段起点", "Segment start updated"));
    }
    else {
        setStatus(tr("请将播放位置移到选中片段内部",
                     "Move the playhead inside the selected clip"),
                  true);
    }
    refreshControls();
}

void RecordingEditor::actionSetEnd()
{
    if (m_busy.load() || !m_valid || m_segments.empty()) {
        return;
    }
    auto &segment = m_segments[static_cast<std::size_t>(m_selectedSegment)];
    if (m_playheadMs < segment.endMs - 50.0 && m_playheadMs > segment.startMs) {
        segment.endMs = m_playheadMs;
        setStatus(tr("已设置片段终点", "Segment end updated"));
    }
    else {
        setStatus(tr("请将播放位置移到选中片段内部",
                     "Move the playhead inside the selected clip"),
                  true);
    }
    refreshControls();
}

void RecordingEditor::actionSplit()
{
    if (m_busy.load() || !m_valid || m_segments.empty()) {
        return;
    }
    int index = -1;
    const auto &selected =
        m_segments[static_cast<std::size_t>(m_selectedSegment)];
    if (m_playheadMs > selected.startMs && m_playheadMs < selected.endMs) {
        index = m_selectedSegment;
    }
    if (index < 0) {
        index = segmentAt(m_playheadMs);
    }
    if (index >= 0 &&
        m_playheadMs >
            m_segments[static_cast<std::size_t>(index)].startMs + 50.0 &&
        m_playheadMs < m_segments[static_cast<std::size_t>(index)].endMs - 50.0)
    {
        const core::VideoSegment original =
            m_segments[static_cast<std::size_t>(index)];
        m_segments[static_cast<std::size_t>(index)].endMs = m_playheadMs;
        m_segments.insert(m_segments.begin() + index + 1,
                          core::VideoSegment{m_playheadMs, original.endMs});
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
    if (m_segments.size() <= 1) {
        setStatus(tr("至少保留一个片段", "Keep at least one clip"), true);
    }
    else {
        m_segments.erase(m_segments.begin() + m_selectedSegment);
        m_selectedSegment = std::clamp(m_selectedSegment, 0,
                                       static_cast<int>(m_segments.size()) - 1);
        setStatus(tr("已删除选中片段", "Clip deleted"));
    }
    refreshControls();
}

void RecordingEditor::actionReset()
{
    if (m_busy.load() || !m_valid) {
        return;
    }
    m_segments = {core::VideoSegment{0.0, m_info.durationMs}};
    m_selectedSegment = 0;
    setStatus(tr("已重置剪辑", "Timeline reset"));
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
    if (m_timeLabel != R_INVALID_ID) {
        const std::string text = formatTime(m_playheadMs, false) + " / " +
                                 formatTime(m_info.durationMs, false);
        Rlabel_set_text(m_timeLabel, text.c_str());
    }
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
        float x = 0.0f;
        float y = 0.0f;
        float width = 0.0f;
        float height = 0.0f;
        Rwidget_get_rect(m_timelineWidget, &x, &y, &width, &height);
        if (m_selectedSegment >= 0 &&
            m_selectedSegment < static_cast<int>(m_segments.size()))
        {
            const auto &selected =
                m_segments[static_cast<std::size_t>(m_selectedSegment)];
            const float startX = timelineXFromTime(selected.startMs, width);
            const float endX = timelineXFromTime(selected.endMs, width);
            if (std::abs(localX - startX) <= 8.0f) {
                m_dragMode = 2;
                return R_TRUE;
            }
            if (std::abs(localX - endX) <= 8.0f) {
                m_dragMode = 3;
                return R_TRUE;
            }
        }
        const int hit = segmentAt(timeMs);
        if (hit >= 0) {
            m_selectedSegment = hit;
        }
        m_dragMode = 1;
        m_playheadMs = std::clamp(timeMs, 0.0, m_info.durationMs);
        onTimelinePlayheadChanged();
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
        if (m_dragMode == 1) {
            m_playheadMs = std::clamp(timeMs, 0.0, m_info.durationMs);
        }
        else if (!m_segments.empty()) {
            auto &segment = m_segments[static_cast<std::size_t>(
                std::clamp(m_selectedSegment, 0,
                           static_cast<int>(m_segments.size()) - 1))];
            if (m_dragMode == 2) {
                const double prevEnd =
                    m_selectedSegment > 0
                        ? m_segments[static_cast<std::size_t>(
                                         m_selectedSegment - 1)]
                              .endMs
                        : 0.0;
                segment.startMs = std::clamp(
                    timeMs, prevEnd, std::max(prevEnd, segment.endMs - 50.0));
            }
            else {
                const double nextStart =
                    m_selectedSegment + 1 < static_cast<int>(m_segments.size())
                        ? m_segments[static_cast<std::size_t>(
                                         m_selectedSegment + 1)]
                              .startMs
                        : m_info.durationMs;
                segment.endMs = std::clamp(
                    timeMs, std::min(nextStart, segment.startMs + 50.0),
                    nextStart);
            }
        }
        onTimelinePlayheadChanged();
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
    Rdraw_rect(painter, 0.0f, 0.0f, width, height, 4.0f, 0.16f, 0.17f, 0.2f,
               1.0f);
    if (!m_valid) {
        return;
    }
    const float trackLeft = 6.0f;
    const float trackRight = width - 6.0f;
    const float trackTop = 8.0f;
    const float trackHeight = height - 16.0f;
    for (std::size_t i = 0; i < m_segments.size(); ++i) {
        const auto &segment = m_segments[i];
        const float x0 = timelineXFromTime(segment.startMs, width);
        const float x1 = timelineXFromTime(segment.endMs, width);
        const bool selected = static_cast<int>(i) == m_selectedSegment;
        Rdraw_rect(painter, x0, trackTop, std::max(1.0f, x1 - x0), trackHeight,
                   3.0f, selected ? 0.26f : 0.18f, selected ? 0.56f : 0.38f,
                   0.95f, 0.9f);
        if (selected) {
            Rdraw_rect_outline(painter, x0, trackTop, x1 - x0, trackHeight,
                               3.0f, 2.0f, 1.0f, 0.9f, 0.5f, 1.0f);
            Rdraw_rect(painter, x0 - 2.0f, trackTop - 4.0f, 4.0f,
                       trackHeight + 8.0f, 2.0f, 1.0f, 0.92f, 0.55f, 1.0f);
            Rdraw_rect(painter, x1 - 2.0f, trackTop - 4.0f, 4.0f,
                       trackHeight + 8.0f, 2.0f, 1.0f, 0.92f, 0.55f, 1.0f);
        }
    }
    const float playX = timelineXFromTime(m_playheadMs, width);
    Rdraw_rect(painter, playX - 1.0f, 1.0f, 2.0f, height - 2.0f, 1.0f, 1.0f,
               0.45f, 0.35f, 1.0f);
    (void)trackLeft;
    (void)trackRight;
}
} // namespace zenny::gui
