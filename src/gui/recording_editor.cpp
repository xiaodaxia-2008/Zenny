#include "recording_editor.h"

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
void addUtf8(std::string &text, std::uint32_t codepoint)
{
    if (codepoint <= 0x7F) {
        text.push_back(static_cast<char>(codepoint));
    }
    else if (codepoint <= 0x7FF) {
        text.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
        text.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    }
    else if (codepoint <= 0xFFFF) {
        text.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
        text.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        text.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    }
    else {
        text.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
        text.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
        text.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        text.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    }
}

void popUtf8(std::string &text)
{
    while (!text.empty()) {
        const unsigned char byte = static_cast<unsigned char>(text.back());
        text.pop_back();
        if ((byte & 0xC0u) != 0x80u) {
            break;
        }
    }
}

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

void drawTextLeft(RPainter *painter, const std::string &text, float x, float y,
                  float size, float r, float g, float b, float a)
{
    Rdraw_text(painter, R_INVALID_ID, size, x, y, text.c_str(), r, g, b, a);
}

void drawTextCentered(RPainter *painter, const std::string &text, float x,
                      float y, float width, float height, float size, float r,
                      float g, float b, float a)
{
    float textWidth = 0.0f;
    float textHeight = 0.0f;
    Rfont_measure_text(R_INVALID_ID, size, text.c_str(), &textWidth,
                       &textHeight);
    Rdraw_text(painter, R_INVALID_ID, size, x + (width - textWidth) * 0.5f,
               y + (height - textHeight) * 0.5f, text.c_str(), r, g, b, a);
}

bool contains(const zenny::gui::RecordingEditor::Rect &rect, float x, float y)
{
    return x >= rect.left && x <= rect.right && y >= rect.top &&
           y <= rect.bottom;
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

bool RecordingEditor::loadVideo(const std::filesystem::path &path)
{
    m_path = path;
    m_error.clear();
    m_valid = false;
    m_editor = core::createVideoEditor();
    if (!m_editor) {
        m_error = "video editor is not available";
        setStatus(m_error, true);
        return false;
    }
    auto info = m_editor->probe(m_path);
    if (!info) {
        m_error = info.error();
        setStatus(m_error, true);
        if (m_window != R_INVALID_ID) {
            Rwindow_request_redraw(m_window);
        }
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
    m_subtitleScroll = 0;
    m_burnSubtitles = false;
    m_dragMode = 0;
    m_previewTimeMs = -1.0;
    setStatus(m_valid ? tr("已导入视频", "Video loaded")
                      : tr("无效的视频文件", "Invalid video file"),
              !m_valid);
    if (m_valid) {
        requestPreview(0.0);
    }
    else if (m_window != R_INVALID_ID) {
        Rwindow_request_redraw(m_window);
    }
    return m_valid;
}

void RecordingEditor::buildUi()
{
    m_window = Rwindow_create("Zenny Video Editor", 1040, 720, R_WINDOW_HIDDEN);
    if (m_window == R_INVALID_ID) {
        return;
    }
    Rwindow_set_title(m_window, tr("Zenny 视频剪辑", "Zenny Video Editor"));
    Rwindow_set_close_callback(m_window, &RecordingEditor::closeEntry, this);
    m_widget = Rwidget_create(R_WIDGET_CUSTOM);
    Rwidget_set_focusable(m_widget, R_TRUE);
    Rcustom_set_paint_callback(m_widget, &RecordingEditor::paintEntry, this);
    Rwidget_set_event_callback(m_widget, &RecordingEditor::eventEntry, this);
    Rwindow_set_content(m_window, m_widget);
    m_timer = Rtimer_create(0.15, R_TRUE, &RecordingEditor::timerEntry, this);
}

void RecordingEditor::show()
{
    if (m_window == R_INVALID_ID) {
        buildUi();
    }
    if (m_valid && m_previewTexture == R_INVALID_ID) {
        requestPreview(m_playheadMs);
    }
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

void RecordingEditor::paintEntry(Rid, RPainter *painter, float width,
                                 float height, void *userData)
{
    auto *self = static_cast<RecordingEditor *>(userData);
    if (self) {
        self->paint(painter, width, height);
    }
}

int RecordingEditor::eventEntry(Rid, const REvent *event, void *userData)
{
    auto *self = static_cast<RecordingEditor *>(userData);
    return self && event ? self->handleEvent(event) : R_FALSE;
}

void RecordingEditor::timerEntry(Rid, void *userData)
{
    auto *self = static_cast<RecordingEditor *>(userData);
    if (self) {
        self->tick();
    }
}

RecordingEditor::Rect RecordingEditor::previewRect(float width,
                                                   float height) const
{
    const float left = 20.0f;
    const float top = 16.0f;
    const float right = width - 20.0f;
    const float bottom = height - 300.0f;
    return Rect{left, top, right, bottom};
}

RecordingEditor::Rect RecordingEditor::timelineRect() const
{
    return Rect{30.0f, 454.0f, 1010.0f, 482.0f};
}

RecordingEditor::Rect RecordingEditor::buttonRect(int index) const
{
    static constexpr float row1Lefts[] = {30.0f,  156.0f, 282.0f,
                                          408.0f, 534.0f, 660.0f};
    static constexpr float row1Rights[] = {148.0f, 274.0f, 400.0f,
                                           526.0f, 652.0f, 778.0f};
    static constexpr float row2Lefts[] = {30.0f, 200.0f, 370.0f, 510.0f,
                                          690.0f};
    static constexpr float row2Rights[] = {190.0f, 360.0f, 500.0f, 680.0f,
                                           800.0f};
    if (index >= 0 && index < 6) {
        return Rect{row1Lefts[index], 496.0f, row1Rights[index], 528.0f};
    }
    if (index >= 6 && index < 11) {
        const int i = index - 6;
        return Rect{row2Lefts[i], 536.0f, row2Rights[i], 568.0f};
    }
    return {};
}

RecordingEditor::Rect RecordingEditor::subtitleRowRect(int row) const
{
    const float top = 588.0f + static_cast<float>(row) * 22.0f;
    return Rect{34.0f, top, 1006.0f, top + 20.0f};
}

int RecordingEditor::hitButton(float x, float y) const
{
    for (int i = 0; i < 11; ++i) {
        if (contains(buttonRect(i), x, y)) {
            return i;
        }
    }
    return -1;
}

bool RecordingEditor::isButtonEnabled(int index) const
{
    if (index == 0 || index == 10) {
        return !m_busy.load();
    }
    if (!m_valid || m_busy.load()) {
        return false;
    }
    if (index == 7) {
        return m_info.hasAudio;
    }
    return true;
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

void RecordingEditor::setStatus(std::string text, bool error)
{
    m_status = std::move(text);
    m_statusError = error;
    if (m_window != R_INVALID_ID) {
        Rwindow_request_redraw(m_window);
    }
}

void RecordingEditor::destroyPreviewTexture()
{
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
    m_previewTimeMs = frame->timestampMs;
    if (m_window != R_INVALID_ID) {
        Rwindow_request_redraw(m_window);
    }
}

void RecordingEditor::appendCodepoint(std::uint32_t codepoint)
{
    if (m_selectedCue < 0 ||
        m_selectedCue >= static_cast<int>(m_subtitles.size()) || m_busy.load())
    {
        return;
    }
    if (codepoint >= 32) {
        addUtf8(m_subtitles[static_cast<std::size_t>(m_selectedCue)].text,
                codepoint);
        if (m_window != R_INVALID_ID) {
            Rwindow_request_redraw(m_window);
        }
    }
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
        return;
    }
    if (!m_subtitleContext) {
        setStatus(tr("语音识别服务不可用", "Speech service unavailable"), true);
        return;
    }
    m_cancelTasks.store(false);
    m_busyProgress.store(0.0);
    m_busy.store(true);
    m_busyIsSubtitle = true;
    setStatus(tr("正在识别字幕...", "Generating subtitles..."));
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
                    return;
                }
                editor->m_subtitles = std::move(done->cues);
                editor->m_selectedCue = editor->m_subtitles.empty() ? -1 : 0;
                editor->m_subtitleScroll = 0;
                editor->setStatus(
                    editor->tr("字幕生成完成", "Subtitles generated"));
                if (!editor->m_subtitles.empty()) {
                    editor->requestPreview(editor->m_subtitles.front().startMs);
                }
                if (editor->m_window != R_INVALID_ID) {
                    Rwindow_request_redraw(editor->m_window);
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
                    return;
                }
                editor->setStatus(
                    (editor->m_chinese ? "导出成功：" : "Exported: ") +
                        pathToUtf8(editor->m_lastExportPath),
                    false);
                if (editor->m_window != R_INVALID_ID) {
                    Rwindow_request_redraw(editor->m_window);
                }
            },
            completion);
    });
}

void RecordingEditor::exportSrt()
{
    const auto cues = editedSubtitles();
    if (cues.empty()) {
        setStatus(tr("没有字幕可导出", "No subtitles to export"), true);
        return;
    }
    std::filesystem::path output = m_path;
    output.replace_filename(m_path.stem().string() + ".srt");
    std::ofstream file(output, std::ios::binary | std::ios::trunc);
    if (!file) {
        setStatus(tr("无法写入字幕文件", "Cannot write subtitle file"), true);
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
}

int RecordingEditor::handleEvent(const REvent *event)
{
    if (!event) {
        return R_FALSE;
    }
    switch (event->type) {
    case R_EVENT_MOUSE_MOVE: {
        const int hovered = hitButton(event->x, event->y);
        if (hovered != m_hoveredButton) {
            m_hoveredButton = hovered;
            if (m_widget != R_INVALID_ID) {
                Rwidget_set_cursor(m_widget, hovered >= 0 ? R_CURSOR_HAND
                                                          : R_CURSOR_ARROW);
            }
            if (m_window != R_INVALID_ID) {
                Rwindow_request_redraw(m_window);
            }
        }
        if (m_dragMode != 0 && m_valid && !m_segments.empty()) {
            const Rect track = timelineRect();
            const float t =
                std::clamp((event->x - track.left) /
                               std::max(1.0f, track.right - track.left),
                           0.0f, 1.0f);
            const double timeMs = static_cast<double>(t) * m_info.durationMs;
            if (m_dragMode == 1) {
                m_playheadMs = std::clamp(timeMs, 0.0, m_info.durationMs);
            }
            else {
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
                    segment.startMs =
                        std::clamp(timeMs, prevEnd,
                                   std::max(prevEnd, segment.endMs - 50.0));
                }
                else {
                    const double nextStart =
                        m_selectedSegment + 1 <
                                static_cast<int>(m_segments.size())
                            ? m_segments[static_cast<std::size_t>(
                                             m_selectedSegment + 1)]
                                  .startMs
                            : m_info.durationMs;
                    segment.endMs = std::clamp(
                        timeMs, std::min(nextStart, segment.startMs + 50.0),
                        nextStart);
                }
                m_playheadMs = std::clamp(m_playheadMs, 0.0, m_info.durationMs);
            }
            if (m_window != R_INVALID_ID) {
                Rwindow_request_redraw(m_window);
            }
        }
        return R_TRUE;
    }
    case R_EVENT_MOUSE_UP:
        if (m_dragMode != 0) {
            m_dragMode = 0;
            requestPreview(m_playheadMs);
        }
        return R_TRUE;
    case R_EVENT_MOUSE_DOWN: {
        if (event->button != R_MOUSE_LEFT) {
            return R_TRUE;
        }
        if (m_busy.load()) {
            return R_TRUE;
        }
        const int button = hitButton(event->x, event->y);
        if (button >= 0) {
            if (!isButtonEnabled(button)) {
                if (button == 7 && m_valid) {
                    setStatus(
                        tr("该视频没有音频轨道", "Video has no audio track"),
                        true);
                }
                return R_TRUE;
            }
            switch (button) {
            case 0:
                openVideoDialog();
                break;
            case 1: {
                const auto &segment =
                    m_segments[static_cast<std::size_t>(m_selectedSegment)];
                if (m_playheadMs > segment.startMs + 50.0 &&
                    m_playheadMs < segment.endMs)
                {
                    m_segments[static_cast<std::size_t>(m_selectedSegment)]
                        .startMs = m_playheadMs;
                    setStatus(tr("已设置片段起点", "Segment start updated"));
                }
                else {
                    setStatus(tr("请将播放位置移到选中片段内部",
                                 "Move the playhead inside the selected clip"),
                              true);
                }
                break;
            }
            case 2: {
                const auto &segment =
                    m_segments[static_cast<std::size_t>(m_selectedSegment)];
                if (m_playheadMs < segment.endMs - 50.0 &&
                    m_playheadMs > segment.startMs)
                {
                    m_segments[static_cast<std::size_t>(m_selectedSegment)]
                        .endMs = m_playheadMs;
                    setStatus(tr("已设置片段终点", "Segment end updated"));
                }
                else {
                    setStatus(tr("请将播放位置移到选中片段内部",
                                 "Move the playhead inside the selected clip"),
                              true);
                }
                break;
            }
            case 3: {
                int index = -1;
                if (m_selectedSegment >= 0 &&
                    m_selectedSegment < static_cast<int>(m_segments.size()))
                {
                    const auto &selected =
                        m_segments[static_cast<std::size_t>(m_selectedSegment)];
                    if (m_playheadMs > selected.startMs &&
                        m_playheadMs < selected.endMs)
                    {
                        index = m_selectedSegment;
                    }
                }
                if (index < 0) {
                    index = segmentAt(m_playheadMs);
                }
                if (index >= 0 &&
                    m_playheadMs >
                        m_segments[static_cast<std::size_t>(index)].startMs +
                            50.0 &&
                    m_playheadMs <
                        m_segments[static_cast<std::size_t>(index)].endMs -
                            50.0)
                {
                    const core::VideoSegment original =
                        m_segments[static_cast<std::size_t>(index)];
                    m_segments[static_cast<std::size_t>(index)].endMs =
                        m_playheadMs;
                    m_segments.insert(
                        m_segments.begin() + index + 1,
                        core::VideoSegment{m_playheadMs, original.endMs});
                    m_selectedSegment = index + 1;
                    setStatus(tr("已在播放处分割片段", "Clip split"));
                }
                else {
                    setStatus(tr("播放位置必须在片段内部且离边缘超过 50ms",
                                 "Playhead must be inside a clip"),
                              true);
                }
                break;
            }
            case 4:
                if (m_segments.size() <= 1) {
                    setStatus(tr("至少保留一个片段", "Keep at least one clip"),
                              true);
                }
                else {
                    m_segments.erase(m_segments.begin() + m_selectedSegment);
                    m_selectedSegment =
                        std::clamp(m_selectedSegment, 0,
                                   static_cast<int>(m_segments.size()) - 1);
                    setStatus(tr("已删除选中片段", "Clip deleted"));
                }
                break;
            case 5:
                m_segments = {core::VideoSegment{0.0, m_info.durationMs}};
                m_selectedSegment = 0;
                setStatus(tr("已重置剪辑", "Timeline reset"));
                break;
            case 6:
                m_burnSubtitles = !m_burnSubtitles;
                break;
            case 7:
                startSubtitleGeneration();
                break;
            case 8:
                exportSrt();
                break;
            case 9:
                startExport();
                break;
            case 10:
                Rwindow_hide(m_window);
                break;
            default:
                break;
            }
            if (m_window != R_INVALID_ID) {
                Rwindow_request_redraw(m_window);
            }
            return R_TRUE;
        }
        if (!m_valid) {
            return R_TRUE;
        }
        const Rect track = timelineRect();
        if (contains(track, event->x, event->y)) {
            const double t = static_cast<double>(
                std::clamp((event->x - track.left) /
                               std::max(1.0f, track.right - track.left),
                           0.0f, 1.0f));
            const double timeMs = t * m_info.durationMs;
            if (m_selectedSegment >= 0 &&
                m_selectedSegment < static_cast<int>(m_segments.size()))
            {
                const auto &selected =
                    m_segments[static_cast<std::size_t>(m_selectedSegment)];
                const float startX =
                    track.left +
                    static_cast<float>(selected.startMs / m_info.durationMs) *
                        (track.right - track.left);
                const float endX =
                    track.left +
                    static_cast<float>(selected.endMs / m_info.durationMs) *
                        (track.right - track.left);
                if (std::abs(event->x - startX) <= 8.0f) {
                    m_dragMode = 2;
                    return R_TRUE;
                }
                if (std::abs(event->x - endX) <= 8.0f) {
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
            return R_TRUE;
        }
        for (int row = 0; row < 4; ++row) {
            const int cue = m_subtitleScroll + row;
            if (cue >= 0 && cue < static_cast<int>(m_subtitles.size()) &&
                contains(subtitleRowRect(row), event->x, event->y))
            {
                m_selectedCue = cue;
                requestPreview(
                    m_subtitles[static_cast<std::size_t>(cue)].startMs);
                return R_TRUE;
            }
        }
        return R_TRUE;
    }
    case R_EVENT_KEY_DOWN: {
        if (m_busy.load() || !m_valid) {
            return R_FALSE;
        }
        if (event->key == R_KEY_BACKSPACE && m_selectedCue >= 0 &&
            m_selectedCue < static_cast<int>(m_subtitles.size()))
        {
            popUtf8(m_subtitles[static_cast<std::size_t>(m_selectedCue)].text);
            if (m_window != R_INVALID_ID) {
                Rwindow_request_redraw(m_window);
            }
            return R_TRUE;
        }
        if (event->key == R_KEY_DELETE && m_selectedCue >= 0 &&
            m_selectedCue < static_cast<int>(m_subtitles.size()))
        {
            m_subtitles.erase(m_subtitles.begin() + m_selectedCue);
            m_selectedCue =
                m_subtitles.empty()
                    ? -1
                    : std::min(m_selectedCue,
                               static_cast<int>(m_subtitles.size()) - 1);
            if (m_window != R_INVALID_ID) {
                Rwindow_request_redraw(m_window);
            }
            return R_TRUE;
        }
        if (event->key == R_KEY_LEFT || event->key == R_KEY_RIGHT) {
            const double step = event->key == R_KEY_LEFT ? -1.0 : 1.0;
            const double target = std::clamp(
                m_playheadMs + step * 1000.0 / std::max(1.0, m_info.fps), 0.0,
                m_info.durationMs);
            requestPreview(target);
            return R_TRUE;
        }
        return R_FALSE;
    }
    case R_EVENT_TEXT:
        appendCodepoint(event->codepoint);
        return R_TRUE;
    default:
        break;
    }
    return R_FALSE;
}

void RecordingEditor::tick()
{
    if (m_busy.load() && m_window != R_INVALID_ID) {
        Rwindow_request_redraw(m_window);
    }
}

void RecordingEditor::paint(RPainter *painter, float width, float height)
{
    Rdraw_rect(painter, 0.0f, 0.0f, width, height, 0.0f, 0.075f, 0.08f, 0.1f,
               1.0f);
    drawTextLeft(painter, tr("Zenny 视频剪辑", "Zenny Video Editor"), 24.0f,
                 12.0f, 18.0f, 0.95f, 0.95f, 0.97f, 1.0f);
    if (!m_path.empty()) {
        drawTextLeft(painter, pathToUtf8(m_path.filename()), 240.0f, 18.0f,
                     12.0f, 0.65f, 0.68f, 0.74f, 1.0f);
    }

    const Rect preview = previewRect(width, height);
    Rdraw_rect(painter, preview.left, preview.top, preview.right - preview.left,
               preview.bottom - preview.top, 6.0f, 0.03f, 0.03f, 0.04f, 1.0f);
    if (!m_valid) {
        const std::string message =
            m_error.empty()
                ? tr("点击“打开视频”导入已有的视频文件",
                     "Click Open Video to import an existing video")
                : tr("无法打开视频：", "Cannot open video: ") + m_error;
        drawTextCentered(
            painter, message, preview.left, preview.top,
            preview.right - preview.left, preview.bottom - preview.top, 15.0f,
            m_error.empty() ? 0.72f : 1.0f, m_error.empty() ? 0.75f : 0.55f,
            m_error.empty() ? 0.82f : 0.55f, 1.0f);
    }
    else if (m_previewTexture != R_INVALID_ID && m_previewWidth > 0 &&
             m_previewHeight > 0)
    {
        const float availW = preview.right - preview.left;
        const float availH = preview.bottom - preview.top;
        const float scale =
            std::min(availW / static_cast<float>(m_previewWidth),
                     availH / static_cast<float>(m_previewHeight));
        const float drawW = static_cast<float>(m_previewWidth) * scale;
        const float drawH = static_cast<float>(m_previewHeight) * scale;
        const float x = preview.left + (availW - drawW) * 0.5f;
        const float y = preview.top + (availH - drawH) * 0.5f;
        Rdraw_image(painter, m_previewTexture, x, y, drawW, drawH, 1.0f, 1.0f,
                    1.0f, 1.0f);
        if (m_burnSubtitles) {
            for (const auto &cue : m_subtitles) {
                if (m_playheadMs >= cue.startMs && m_playheadMs <= cue.endMs &&
                    !cue.text.empty())
                {
                    Rdraw_rect(painter, x + drawW * 0.12f, y + drawH * 0.82f,
                               drawW * 0.76f, drawH * 0.12f, 4.0f, 0.0f, 0.0f,
                               0.0f, 0.55f);
                    drawTextCentered(painter, cue.text, x + drawW * 0.12f,
                                     y + drawH * 0.82f, drawW * 0.76f,
                                     drawH * 0.12f, 16.0f, 1.0f, 1.0f, 1.0f,
                                     1.0f);
                    break;
                }
            }
        }
    }

    const std::string timeLine = formatTime(m_playheadMs, false) + " / " +
                                 formatTime(m_info.durationMs, false);
    drawTextLeft(painter, timeLine, 30.0f, 424.0f, 14.0f, 0.9f, 0.92f, 0.96f,
                 1.0f);
    if (m_valid && !m_segments.empty()) {
        const auto &selected = m_segments[static_cast<std::size_t>(std::clamp(
            m_selectedSegment, 0, static_cast<int>(m_segments.size()) - 1))];
        const std::string clipInfo =
            tr("片段 ", "Clip ") + std::to_string(m_selectedSegment + 1) + "/" +
            std::to_string(m_segments.size()) + "  " +
            formatTime(selected.startMs, false) + " - " +
            formatTime(selected.endMs, false);
        drawTextLeft(painter, clipInfo, 300.0f, 424.0f, 13.0f, 0.7f, 0.82f,
                     0.96f, 1.0f);
    }
    if (m_busy.load()) {
        const std::string progress =
            std::string(m_busyIsSubtitle ? tr("识别字幕 ", "Subtitles ")
                                         : tr("导出中 ", "Exporting ")) +
            std::to_string(static_cast<int>(
                std::clamp(m_busyProgress.load(), 0.0, 1.0) * 100.0)) +
            "%";
        drawTextLeft(painter, progress, 850.0f, 424.0f, 13.0f, 1.0f, 0.82f,
                     0.4f, 1.0f);
    }

    // Timeline with multi-segment support.
    const Rect track = timelineRect();
    Rdraw_rect(painter, track.left, track.top, track.right - track.left,
               track.bottom - track.top, 4.0f, 0.16f, 0.17f, 0.2f, 1.0f);
    if (m_valid) {
        const double duration = std::max(1.0, m_info.durationMs);
        for (std::size_t i = 0; i < m_segments.size(); ++i) {
            const auto &segment = m_segments[i];
            const float x0 =
                track.left + static_cast<float>(segment.startMs / duration) *
                                 (track.right - track.left);
            const float x1 =
                track.left + static_cast<float>(segment.endMs / duration) *
                                 (track.right - track.left);
            const bool selected = static_cast<int>(i) == m_selectedSegment;
            Rdraw_rect(painter, x0, track.top + 2.0f, std::max(1.0f, x1 - x0),
                       track.bottom - track.top - 4.0f, 3.0f,
                       selected ? 0.26f : 0.18f, selected ? 0.56f : 0.38f,
                       0.95f, 0.9f);
            if (selected) {
                Rdraw_rect_outline(painter, x0, track.top, x1 - x0,
                                   track.bottom - track.top, 3.0f, 2.0f, 1.0f,
                                   0.9f, 0.5f, 1.0f);
                Rdraw_rect(painter, x0 - 2.0f, track.top - 4.0f, 4.0f,
                           track.bottom - track.top + 8.0f, 2.0f, 1.0f, 0.92f,
                           0.55f, 1.0f);
                Rdraw_rect(painter, x1 - 2.0f, track.top - 4.0f, 4.0f,
                           track.bottom - track.top + 8.0f, 2.0f, 1.0f, 0.92f,
                           0.55f, 1.0f);
            }
        }
        const float playX =
            track.left + static_cast<float>(m_playheadMs / duration) *
                             (track.right - track.left);
        Rdraw_rect(painter, playX - 1.0f, track.top - 5.0f, 2.0f,
                   track.bottom - track.top + 10.0f, 1.0f, 1.0f, 0.45f, 0.35f,
                   1.0f);
    }

    const std::string burnLabel =
        std::string(tr("烧录字幕: ", "Burn subs: ")) +
        (m_burnSubtitles ? tr("开", "On") : tr("关", "Off"));
    const char *labels[11] = {
        tr("打开视频", "Open Video"),
        tr("设为片段起点", "Set clip start"),
        tr("设为片段终点", "Set clip end"),
        tr("在播放处分割", "Split at playhead"),
        tr("删除选中片段", "Delete clip"),
        tr("重置剪辑", "Reset edit"),
        burnLabel.c_str(),
        m_busy.load() && m_busyIsSubtitle ? tr("识别中...", "Recognizing...")
                                          : tr("生成字幕", "Subtitles"),
        tr("导出 SRT", "Export SRT"),
        m_busy.load() && !m_busyIsSubtitle ? tr("导出中...", "Exporting...")
                                           : tr("导出视频", "Export video"),
        tr("关闭", "Close"),
    };
    for (int i = 0; i < 11; ++i) {
        const Rect rect = buttonRect(i);
        const bool enabled = isButtonEnabled(i);
        const bool hovered = i == m_hoveredButton && enabled;
        const bool primary = i == 9;
        const bool active = i == 6 && m_burnSubtitles;
        float r = primary ? 0.16f : 0.2f;
        float g = primary ? 0.45f : 0.22f;
        float b = primary ? 0.92f : 0.26f;
        if (active) {
            r = 0.16f;
            g = 0.48f;
            b = 0.85f;
        }
        if (hovered) {
            r += 0.12f;
            g += 0.12f;
            b += 0.12f;
        }
        Rdraw_rect(painter, rect.left, rect.top, rect.right - rect.left,
                   rect.bottom - rect.top, 5.0f, r, g, b,
                   enabled ? 1.0f : 0.4f);
        drawTextCentered(painter, labels[i], rect.left, rect.top,
                         rect.right - rect.left, rect.bottom - rect.top, 11.0f,
                         1.0f, 1.0f, 1.0f, enabled ? 1.0f : 0.45f);
    }

    Rdraw_rect(painter, 30.0f, 580.0f, 980.0f, 104.0f, 5.0f, 0.11f, 0.115f,
               0.14f, 1.0f);
    if (m_subtitles.empty()) {
        drawTextLeft(
            painter,
            tr("暂无字幕：点击“生成字幕”使用语音识别自动生成",
               "No subtitles yet: click Subtitles to recognize speech"),
            42.0f, 592.0f, 12.0f, 0.6f, 0.63f, 0.7f, 1.0f);
    }
    else {
        if (m_selectedCue >= 0) {
            const int maxScroll =
                std::max(0, static_cast<int>(m_subtitles.size()) - 4);
            m_subtitleScroll = std::clamp(m_selectedCue >= m_subtitleScroll + 4
                                              ? m_selectedCue - 3
                                              : m_subtitleScroll,
                                          0, maxScroll);
            if (m_selectedCue < m_subtitleScroll) {
                m_subtitleScroll = m_selectedCue;
            }
        }
        for (int row = 0; row < 4; ++row) {
            const int cueIndex = m_subtitleScroll + row;
            if (cueIndex < 0 ||
                cueIndex >= static_cast<int>(m_subtitles.size()))
            {
                break;
            }
            const auto &cue = m_subtitles[static_cast<std::size_t>(cueIndex)];
            const Rect rowRect = subtitleRowRect(row);
            if (cueIndex == m_selectedCue) {
                Rdraw_rect(painter, rowRect.left, rowRect.top,
                           rowRect.right - rowRect.left,
                           rowRect.bottom - rowRect.top, 3.0f, 0.16f, 0.35f,
                           0.62f, 0.75f);
            }
            const std::string label = "[" + formatTime(cue.startMs, false) +
                                      " - " + formatTime(cue.endMs, false) +
                                      "] " + cue.text;
            drawTextLeft(painter, label, rowRect.left + 6.0f,
                         rowRect.top + 2.0f, 12.0f, 0.93f, 0.94f, 0.97f, 1.0f);
        }
        drawTextLeft(
            painter,
            tr("点击字幕选择并按 Delete 删除，输入文字可修改，Backspace 删字",
               "Click a cue to select, Delete removes it, type to edit, "
               "Backspace deletes"),
            42.0f, 664.0f, 10.5f, 0.5f, 0.53f, 0.6f, 1.0f);
    }

    if (!m_status.empty()) {
        drawTextLeft(painter, m_status, 30.0f, 696.0f, 12.5f,
                     m_statusError ? 1.0f : 0.72f,
                     m_statusError ? 0.45f : 0.86f,
                     m_statusError ? 0.45f : 0.72f, 1.0f);
    }
}
} // namespace zenny::gui
