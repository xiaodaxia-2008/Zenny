#pragma once

#include <Raven.h>

#include <functional>

namespace zenny::gui
{
struct VoiceWaveState
{
    float phase = 0.0f;
    float level = 0.0f;
    // 0=idle/listening, 1=hearing, 2=thinking/recognizing, 3=speaking
    int mode = 0;
    float r = 0.2f;
    float g = 0.45f;
    float b = 0.85f;
    float a = 1.0f;
};

void paintVoiceWave(RPainter *painter, float width, float height,
                    const VoiceWaveState &state, int barCount = 28);

class VoiceCallOverlay final
{
public:
    VoiceCallOverlay() = default;
    ~VoiceCallOverlay();

    VoiceCallOverlay(const VoiceCallOverlay &) = delete;
    VoiceCallOverlay &operator=(const VoiceCallOverlay &) = delete;

    void setCallbacks(std::function<void()> onStop,
                      std::function<void()> onInterrupt,
                      std::function<void()> onRestoreWindow);

    void show();
    void hide();

    bool isVisible() const
    {
        return m_visible;
    }

    void update(const char *statusText, bool showInterrupt,
                const VoiceWaveState &waveState);
    void refreshTheme();
    void refreshLocale();

private:
    void ensureCreated();
    void positionTopCenter();
    void applyTheme();

    static void wavePaintEntry(Rid widget, RPainter *painter, float width,
                               float height, void *userData);
    static void stopClickedEntry(Rid button, void *userData);
    static void interruptClickedEntry(Rid button, void *userData);
    static void restoreClickedEntry(Rid button, void *userData);

    std::function<void()> m_onStop;
    std::function<void()> m_onInterrupt;
    std::function<void()> m_onRestoreWindow;

    Rid m_window = R_INVALID_ID;
    Rid m_pill = R_INVALID_ID;
    Rid m_statusLabel = R_INVALID_ID;
    Rid m_wave = R_INVALID_ID;
    Rid m_interruptBtn = R_INVALID_ID;
    Rid m_restoreBtn = R_INVALID_ID;
    Rid m_restoreIcon = R_INVALID_ID;
    Rid m_stopBtn = R_INVALID_ID;
    Rid m_stopIcon = R_INVALID_ID;
    Rid m_stopTexture = R_INVALID_ID;
    Rid m_restoreTexture = R_INVALID_ID;
    VoiceWaveState m_waveState;
    bool m_visible = false;
    bool m_positioned = false;
};
} // namespace zenny::gui
