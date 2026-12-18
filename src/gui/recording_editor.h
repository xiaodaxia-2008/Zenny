#pragma once

#include "../core/service_runtime.h"
#include "../core/video_editor.h"

#include <Raven.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace zenny::gui
{
class RecordingEditor final
{
public:
    struct Rect
    {
        float left = 0.0f;
        float top = 0.0f;
        float right = 0.0f;
        float bottom = 0.0f;
    };

    RecordingEditor(
        std::filesystem::path path,
        std::shared_ptr<core::ServiceSubtitleContext> subtitleContext,
        bool chinese);
    ~RecordingEditor();

    RecordingEditor(const RecordingEditor &) = delete;
    RecordingEditor &operator=(const RecordingEditor &) = delete;

    void show();
    bool loadVideo(const std::filesystem::path &path);

    Rid window() const
    {
        return m_window;
    }

private:
    static void paintEntry(Rid, RPainter *painter, float width, float height,
                           void *userData);
    static int eventEntry(Rid, const REvent *event, void *userData);
    static void timerEntry(Rid, void *userData);
    static int closeEntry(Rid, void *userData);

    void paint(RPainter *painter, float width, float height);
    int handleEvent(const REvent *event);
    void tick();
    void buildUi();
    void requestPreview(double timeMs);
    void destroyPreviewTexture();
    void startSubtitleGeneration();
    void startExport();
    void exportSrt();
    void openVideoDialog();
    void appendCodepoint(std::uint32_t codepoint);
    void setStatus(std::string text, bool error = false);
    bool isButtonEnabled(int index) const;
    int segmentAt(double timeMs) const;
    std::vector<core::SubtitleCue> editedSubtitles() const;

    Rect previewRect(float width, float height) const;
    Rect timelineRect() const;
    Rect buttonRect(int index) const;
    Rect subtitleRowRect(int row) const;
    int hitButton(float x, float y) const;
    const char *tr(const char *zh, const char *en) const;

    std::filesystem::path m_path;
    std::shared_ptr<core::ServiceSubtitleContext> m_subtitleContext;
    bool m_chinese = true;
    std::unique_ptr<core::VideoEditor> m_editor;
    core::VideoInfo m_info;
    bool m_valid = false;
    std::string m_error;

    Rid m_window = R_INVALID_ID;
    Rid m_widget = R_INVALID_ID;
    Rid m_timer = R_INVALID_ID;
    Rid m_previewTexture = R_INVALID_ID;
    int m_previewWidth = 0;
    int m_previewHeight = 0;
    double m_previewTimeMs = -1.0;

    double m_playheadMs = 0.0;
    std::vector<core::VideoSegment> m_segments;
    int m_selectedSegment = 0;
    int m_dragMode = 0; // 1 playhead, 2 segment start, 3 segment end
    int m_hoveredButton = -1;

    std::vector<core::SubtitleCue> m_subtitles;
    int m_selectedCue = -1;
    int m_subtitleScroll = 0;
    bool m_burnSubtitles = false;
    std::string m_status;
    bool m_statusError = false;

    std::atomic_bool m_busy{false};
    std::atomic_bool m_cancelTasks{false};
    std::atomic<double> m_busyProgress{0.0};
    bool m_busyIsSubtitle = false;
    std::thread m_worker;
    std::filesystem::path m_lastExportPath;
};
} // namespace zenny::gui
