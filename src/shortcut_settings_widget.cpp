#include "shortcut_settings_widget.h"
#include "app_config.h"
#include "hotkey_edit.h"
#include "logging.h"
#include "ui_shortcut_settings_widget.h"
#include "voice_pipeline_controller.h"

#include <QEvent>
#include <QPushButton>
#include <QSignalBlocker>

namespace zenny
{

ShortcutSettingsWidget::ShortcutSettingsWidget(QWidget *parent)
    : QWidget(parent)
{
    SPDLOG_DEBUG("Shortcut settings: constructing UI");
    buildUi();
    SPDLOG_DEBUG("Shortcut settings: translating UI");
    retranslate();
    SPDLOG_DEBUG("Shortcut settings: initializing shortcuts");
    initShortcuts();
    SPDLOG_DEBUG("Shortcut settings: loading shortcuts");
    refreshFromConfig();
    SPDLOG_DEBUG("Shortcut settings: ready");
}

ShortcutSettingsWidget::~ShortcutSettingsWidget() = default;

void ShortcutSettingsWidget::buildUi()
{
    m_ui = std::make_unique<Ui::ShortcutSettingsWidget>();
    m_ui->setupUi(this);
}

void ShortcutSettingsWidget::retranslate()
{
    m_ui->retranslateUi(this);
    for (auto *edit :
         {m_ui->triggerEdit, m_ui->modeSwitchEdit, m_ui->revisionEdit})
    {
        edit->setPlaceholderText(tr("Click here, then press a shortcut"));
        edit->setToolTip(tr("Click here and press the desired shortcut; use "
                            "the clear button to remove it."));
    }
}

void ShortcutSettingsWidget::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) {
        retranslate();
    }
}

void ShortcutSettingsWidget::initShortcuts()
{
    connect(m_ui->triggerApplyBtn, &QPushButton::clicked, this, [this]() {
        appConfig().settings.triggerHotkey =
            m_ui->triggerEdit->hotkeyString().toStdString();
        markConfigDirty();
        if (auto *ctrl = VoicePipelineController::instance()) {
            ctrl->reregisterTriggerHotkey();
        }
        STATUSBAR_INFO("{}", tr("Trigger shortcut applied"));
    });
    connect(m_ui->modeSwitchApplyBtn, &QPushButton::clicked, this, [this]() {
        appConfig().settings.modeSwitchHotkey =
            m_ui->modeSwitchEdit->hotkeyString().toStdString();
        markConfigDirty();
        if (auto *ctrl = VoicePipelineController::instance()) {
            ctrl->reregisterModeSwitchHotkey();
        }
        STATUSBAR_INFO("{}", tr("Mode switch shortcut applied"));
    });
    connect(m_ui->revisionApplyBtn, &QPushButton::clicked, this, [this]() {
        appConfig().settings.revisionHotkey =
            m_ui->revisionEdit->hotkeyString().toStdString();
        markConfigDirty();
        if (auto *ctrl = VoicePipelineController::instance()) {
            ctrl->reregisterRevisionHotkey();
        }
        STATUSBAR_INFO("{}", tr("AI correction shortcut applied"));
    });
}

void ShortcutSettingsWidget::refreshFromConfig()
{
    const QSignalBlocker b1(m_ui->triggerEdit);
    const QSignalBlocker b2(m_ui->modeSwitchEdit);
    const QSignalBlocker b3(m_ui->revisionEdit);
    m_ui->triggerEdit->setHotkeyString(
        QString::fromStdString(appConfig().settings.triggerHotkey));
    m_ui->modeSwitchEdit->setHotkeyString(
        QString::fromStdString(appConfig().settings.modeSwitchHotkey));
    m_ui->revisionEdit->setHotkeyString(
        QString::fromStdString(appConfig().settings.revisionHotkey));
}

} // namespace zenny
