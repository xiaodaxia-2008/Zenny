#pragma once

#include <QPoint>
#include <QString>
#include <QWidget>

class QGraphicsOpacityEffect;
class QLabel;
class QPropertyAnimation;
class QMouseEvent;
class ScrollTextDisplay;

namespace zenny
{

class VoiceOverlay final : public QWidget
{
public:
    explicit VoiceOverlay(QWidget *parent = nullptr);
    ~VoiceOverlay() override;

    void startAnimation();
    void stopAnimation();
    void stopBlinking();
    void setPreviewText(const QString &text);
    void setModeText(const QString &text);

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    void positionOnActiveScreen();
    void savePosition();

    QLabel *m_modeLabel = nullptr;
    ScrollTextDisplay *m_scrollText = nullptr;
    QPropertyAnimation *m_blinkAnimation = nullptr;
    QPoint m_dragOffset;
    bool m_dragging = false;
    bool m_moved = false;
};

} // namespace zenny
