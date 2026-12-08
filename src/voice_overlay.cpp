#include "voice_overlay.h"
#include "app_config.h"
#include "platform_utils.h"
#include "scroll_text_display.h"

#include <QCursor>
#include <QEasingCurve>
#include <QGraphicsOpacityEffect>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPropertyAnimation>
#include <QScreen>

#include <algorithm>

namespace zenny
{

VoiceOverlay::VoiceOverlay(QWidget *parent) : QWidget(parent)
{
    setObjectName("voiceOverlay");
    setWindowFlags(Qt::Tool | Qt::FramelessWindowHint |
                   Qt::WindowStaysOnTopHint | Qt::WindowDoesNotAcceptFocus);
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setWindowOpacity(appConfig().settings.overlayOpacity);
    setFixedHeight(72);

    auto *mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(0, 0, 0, 0);

    auto *container = new QWidget(this);
    container->setObjectName("voiceOverlayContainer");
    container->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto *layout = new QHBoxLayout(container);
    layout->setContentsMargins(14, 6, 8, 6);
    layout->setSpacing(4);

    m_modeLabel = new QLabel(QStringLiteral("🎙"), container);
    m_modeLabel->setObjectName("voiceOverlayMicLabel");
    m_scrollText = new ScrollTextDisplay(container);
    layout->addWidget(m_modeLabel);
    layout->addWidget(m_scrollText);
    mainLayout->addWidget(container);

    auto *effect = new QGraphicsOpacityEffect(m_modeLabel);
    m_modeLabel->setGraphicsEffect(effect);
    m_blinkAnimation = new QPropertyAnimation(effect, "opacity", this);
    m_blinkAnimation->setDuration(1200);
    m_blinkAnimation->setStartValue(1.0);
    m_blinkAnimation->setEndValue(0.15);
    m_blinkAnimation->setLoopCount(-1);
    m_blinkAnimation->setEasingCurve(QEasingCurve::InOutSine);

    setMinimumWidth(320);
}

VoiceOverlay::~VoiceOverlay() = default;

void VoiceOverlay::startAnimation()
{
    m_blinkAnimation->start();
    positionOnActiveScreen();
    // Create the native window without allowing Qt to activate it on show.
    setAttribute(Qt::WA_NativeWindow);
    configureNonActivatingOverlay(winId());
    show();
}

void VoiceOverlay::stopAnimation()
{
    if (m_dragging && m_moved) {
        savePosition();
    }
    m_dragging = false;
    m_moved = false;
    stopBlinking();
    hide();
}

void VoiceOverlay::stopBlinking()
{
    m_blinkAnimation->stop();
    static_cast<QGraphicsOpacityEffect *>(m_blinkAnimation->targetObject())
        ->setOpacity(1.0);
}

void VoiceOverlay::setPreviewText(const QString &text)
{
    m_scrollText->setText(text);
}

void VoiceOverlay::setModeText(const QString &text)
{
    m_modeLabel->setText(text);
}

void VoiceOverlay::positionOnActiveScreen()
{
    const auto &settings = appConfig().settings;
    const QPoint saved(settings.overlayPositionX, settings.overlayPositionY);
    if (settings.overlayPositionSaved) {
        QScreen *savedScreen =
            QGuiApplication::screenAt(saved + rect().center());
        if (savedScreen) {
            const QRect area = savedScreen->availableGeometry();
            move(
                std::clamp(saved.x(), area.left(),
                           std::max(area.left(), area.right() - width() + 1)),
                std::clamp(saved.y(), area.top(),
                           std::max(area.top(), area.bottom() - height() + 1)));
            return;
        }
    }
    QPoint cursorPos = QCursor::pos();
    QScreen *screen = QGuiApplication::screenAt(cursorPos);
    if (!screen) {
        screen = QGuiApplication::primaryScreen();
    }
    if (!screen) {
        return;
    }

    QRect workArea = screen->availableGeometry();
    int x = workArea.left() + workArea.width() / 2 - width() / 2;
    if (x < workArea.left()) {
        x = workArea.left() + 8;
    }
    move(x, workArea.bottom() - height() - 30);
}

void VoiceOverlay::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    m_dragging = true;
    m_moved = false;
    m_dragOffset =
        event->globalPosition().toPoint() - frameGeometry().topLeft();
    event->accept();
}

void VoiceOverlay::mouseMoveEvent(QMouseEvent *event)
{
    if (!m_dragging || !(event->buttons() & Qt::LeftButton)) {
        QWidget::mouseMoveEvent(event);
        return;
    }
    const QPoint newPosition = event->globalPosition().toPoint() - m_dragOffset;
    if (newPosition != pos()) {
        move(newPosition);
        m_moved = true;
    }
    event->accept();
}

void VoiceOverlay::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !m_dragging) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    if (m_moved) {
        savePosition();
    }
    m_dragging = false;
    m_moved = false;
    event->accept();
}

void VoiceOverlay::savePosition()
{
    auto &settings = appConfig().settings;
    settings.overlayPositionSaved = true;
    settings.overlayPositionX = pos().x();
    settings.overlayPositionY = pos().y();
    markConfigDirty();
}

} // namespace zenny
