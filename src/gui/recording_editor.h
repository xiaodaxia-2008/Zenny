#pragma once

#include "../core/config_store.h"
#include "../core/service_runtime.h"
#include "../core/video_editor.h"
#include "../core/video_preview_renderer.h"
#include "audio_preview.h"

#include <Raven.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace zenny::gui
{
struct EditorPreviewState;

class RecordingEditor final
{
public:
    RecordingEditor(
        std::filesystem::path path,
        std::shared_ptr<core::ServiceSubtitleContext> subtitleContext,
        std::shared_ptr<core::ConfigStore> configStore, bool chinese);
    ~RecordingEditor();

    RecordingEditor(const RecordingEditor &) = delete;
    RecordingEditor &operator=(const RecordingEditor &) = delete;

    void show();
    void refreshTheme();
    bool loadVideo(const std::filesystem::path &path);

    Rid window() const
    {
        return m_window;
    }

private:
    enum ButtonIndex
    {
        BtnOpen = 0,
        BtnRestart,
        BtnPrevFrame,
        BtnPlay,
        BtnNextFrame,
        BtnSplit,
        BtnDeleteClip,
        BtnRestoreClip,
        BtnBurn,
        BtnSubtitles,
        BtnAiFixSubtitles,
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
    static void qualityDialogEntry(Rid button, void *userData);

    void buildUi();
    void tick();
    void onButtonClicked(Rid button);
    void onSubtitleSelection(int index);

    void refreshControls();
    void updateClipLabel();
    void updateSubtitleOverlay();
    void refreshSubtitleList();
    void selectCue(int index);
    void onSubtitleTextChanged(const char *text);
    void setStatus(std::string text, bool error = false);

    void requestPreview(double timeMs);
    void requestPreviewThrottled(double timeMs);
    void cancelPendingPreview();
    void previewWorkerLoop(std::shared_ptr<EditorPreviewState> state);
    void applyPreviewFrame(core::VideoPreviewFrame frame, bool gpu,
                           std::uint64_t generation);
    void reportPreviewError(std::string message, std::uint64_t generation);
    void destroyPreviewTexture();
    void fallbackToCpuPreview();
    bool renderPendingGpuFrame();
    void startSubtitleGeneration();
    void startSubtitleAiFix();
    void startExport();
    int promptExportQuality();
    void exportSrt();
    void openVideoDialog();

    void actionOpen();
    void actionRestart();
    void actionStepFrame(int direction);
    void actionTogglePlayback();
    void actionSplit();
    void actionDeleteClip();
    void actionRestoreClip();
    void actionBurn();
    void actionSubtitles();
    void actionAiFixSubtitles();
    void actionExportSrt();
    void actionExportVideo();
    void actionClose();
    void actionDeleteCue();

    void startPlayback();
    void stopPlayback();
    void advancePlayback();

    void paintTimeline(RPainter *painter, float width, float height);
    int handleTimelineEvent(const REvent *event);
    void onTimelinePlayheadChanged();
    bool timelineTimeFromX(float x, double &timeMs) const;
    float timelineXFromTime(double timeMs, float width) const;

    int segmentAt(double timeMs) const;
    std::vector<core::SubtitleCue> editedSubtitles() const;
    const char *tr(const char *zh, const char *en) const;

    enum class BusyTask
    {
        None,
        Subtitles,
        AiFix,
        Export
    };

    std::filesystem::path m_path;
    std::shared_ptr<core::ServiceSubtitleContext> m_subtitleContext;
    std::shared_ptr<core::ConfigStore> m_configStore;
    bool m_chinese = true;
    std::unique_ptr<core::VideoEditor> m_editor;
    AudioPreview m_audioPreview;
    core::VideoInfo m_info;
    bool m_valid = false;
    std::string m_error;

    Rid m_window = R_INVALID_ID;
    Rid m_windowSurface = R_INVALID_ID;
    Rid m_headerBorder = R_INVALID_ID;
    Rid m_headerBar = R_INVALID_ID;
    Rid m_previewViewport = R_INVALID_ID;
    Rid m_subtitleBox = R_INVALID_ID;
    Rid m_subtitleOverlay = R_INVALID_ID;
    float m_subtitleMaxWidth = 0.0f;
    float m_subtitleBottomInset = -1.0f;
    float m_subtitleFontSize = 0.0f;
    float m_previewLayoutWidth = 0.0f;
    float m_previewLayoutHeight = 0.0f;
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
    std::unique_ptr<VideoPreviewRenderer> m_vkRenderer;
    core::VideoPreviewFrame m_pendingGpuFrame;
    bool m_hasPendingGpuFrame = false;

    double m_playheadMs = 0.0;
    std::vector<core::VideoSegment> m_segments;
    int m_selectedSegment = 0;
    int m_dragMode = 0; // 1 playhead
    bool m_playing = false;
    std::chrono::steady_clock::time_point m_playbackLastTick{};

    std::vector<core::SubtitleCue> m_subtitles;
    int m_selectedCue = -1;
    bool m_burnSubtitles = false;
    bool m_updatingUi = false;
    std::string m_status;
    bool m_statusError = false;

    std::atomic_bool m_busy{false};
    std::atomic_bool m_cancelTasks{false};
    std::atomic<double> m_busyProgress{0.0};
    BusyTask m_busyTask = BusyTask::None;
    std::thread m_worker;
    std::filesystem::path m_lastExportPath;

    std::shared_ptr<EditorPreviewState> m_previewState;
    std::thread m_previewWorker;
    std::chrono::steady_clock::time_point m_lastPreviewRequest{};
    double m_lastPreviewRequestedMs = -1.0;
    bool m_previewErrorReported = false;
};
} // namespace zenny::gui
