#pragma once

#include "../core/service_runtime.h"
#include "../core/video_editor.h"

#include <Raven.h>

#include <array>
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
    enum ButtonIndex
    {
        BtnOpen = 0,
        BtnSetStart,
        BtnSetEnd,
        BtnSplit,
        BtnDeleteClip,
        BtnReset,
        BtnBurn,
        BtnSubtitles,
        BtnExportSrt,
        BtnExportVideo,
        BtnClose,
        BtnDeleteCue,
        BtnCount,
    };

    static void timelinePaintEntry(Rid, RPainter *painter, float width,
                                   float height, void *userData);
    static int timelineEventEntry(Rid, const REvent *event, void *userData);
    static void timerEntry(Rid, void *userData);
    static int closeEntry(Rid, void *userData);
    static void subtitleSelectionEntry(Rid list, int index, void *userData);
    static void subtitleTextChangedEntry(Rid input, const char *text,
                                         void *userData);

    void buildUi();
    void tick();
    void onButtonClicked(Rid button);
    void onSubtitleSelection(int index);

    void refreshControls();
    void refreshSubtitleList();
    void selectCue(int index);
    void onSubtitleTextChanged(const char *text);
    void setStatus(std::string text, bool error = false);

    void requestPreview(double timeMs);
    void destroyPreviewTexture();
    void startSubtitleGeneration();
    void startExport();
    void exportSrt();
    void openVideoDialog();

    void actionOpen();
    void actionSetStart();
    void actionSetEnd();
    void actionSplit();
    void actionDeleteClip();
    void actionReset();
    void actionBurn();
    void actionSubtitles();
    void actionExportSrt();
    void actionExportVideo();
    void actionClose();
    void actionDeleteCue();

    void paintTimeline(RPainter *painter, float width, float height);
    int handleTimelineEvent(const REvent *event);
    void onTimelinePlayheadChanged();
    bool timelineTimeFromX(float x, double &timeMs) const;
    float timelineXFromTime(double timeMs, float width) const;

    int segmentAt(double timeMs) const;
    std::vector<core::SubtitleCue> editedSubtitles() const;
    const char *tr(const char *zh, const char *en) const;

    std::filesystem::path m_path;
    std::shared_ptr<core::ServiceSubtitleContext> m_subtitleContext;
    bool m_chinese = true;
    std::unique_ptr<core::VideoEditor> m_editor;
    core::VideoInfo m_info;
    bool m_valid = false;
    std::string m_error;

    Rid m_window = R_INVALID_ID;
    Rid m_previewViewport = R_INVALID_ID;
    Rid m_fileLabel = R_INVALID_ID;
    Rid m_timeLabel = R_INVALID_ID;
    Rid m_clipLabel = R_INVALID_ID;
    Rid m_progressLabel = R_INVALID_ID;
    Rid m_timelineWidget = R_INVALID_ID;
    Rid m_subtitleTextInput = R_INVALID_ID;
    Rid m_subtitleList = R_INVALID_ID;
    Rid m_statusLabel = R_INVALID_ID;
    std::array<Rid, BtnCount> m_buttons{};
    Rid m_timer = R_INVALID_ID;

    Rid m_previewTexture = R_INVALID_ID;
    int m_previewWidth = 0;
    int m_previewHeight = 0;

    double m_playheadMs = 0.0;
    std::vector<core::VideoSegment> m_segments;
    int m_selectedSegment = 0;
    int m_dragMode = 0; // 1 playhead, 2 segment start, 3 segment end

    std::vector<core::SubtitleCue> m_subtitles;
    int m_selectedCue = -1;
    bool m_burnSubtitles = false;
    bool m_updatingUi = false;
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
