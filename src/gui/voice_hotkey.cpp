#include "voice_hotkey.h"
#include "hotkey_keys.h"
#include "logging.h"
#include "single_key_hotkey.h"
#include "app_config.h"

#include <QGuiApplication>
#include <QHotkey>
#include <QKeySequence>
#include <QString>

namespace zenny
{

VoiceHotkey::VoiceHotkey(QObject *parent) : QObject(parent)
{
    registerShortcuts();
}

VoiceHotkey::~VoiceHotkey()
{
    unregisterShortcuts();
}

void VoiceHotkey::registerShortcuts()
{
    if (!QHotkey::isPlatformSupported()) {
        SPDLOG_WARN("Global hotkeys are not supported on this platform");
        return;
    }

    // The offscreen plugin reports X11 support but provides no display, which
    // makes QHotkey crash while translating key codes.
    const QString platform = QGuiApplication::platformName();
    if (platform == QLatin1String("offscreen")) {
        SPDLOG_DEBUG("Skipping global hotkeys on headless platform {}",
                     platform.toStdString());
        return;
    }

    registerTriggerShortcut();
    registerModeSwitchShortcut();
    registerRevisionShortcut();
}

void VoiceHotkey::registerTriggerShortcut()
{
    const QString rawKeys =
        QString::fromStdString(appConfig().settings.triggerHotkey).trimmed();

    if (rawKeys.isEmpty()) {
        SPDLOG_DEBUG("Skipping empty trigger hotkey");
        return;
    }

    const QString singleKey = canonicalSingleKeyName(rawKeys);
    if (!singleKey.isEmpty()) {
        auto hotkey = std::make_unique<SingleKeyHotkey>(this);
        connect(hotkey.get(), &SingleKeyHotkey::activated, this,
                [this]() { emit triggerActivated(); });

        if (hotkey->registerKey(singleKey)) {
            m_triggerSingleKeyHotkey = std::move(hotkey);
            SPDLOG_INFO("Trigger hotkey registered: {}",
                        singleKey.toStdString());
        }
        else {
            SPDLOG_WARN("Failed to register trigger hotkey {}",
                        rawKeys.toStdString());
        }
        return;
    }

    const QKeySequence keys(rawKeys);

    if (keys.isEmpty()) {
        SPDLOG_DEBUG("Skipping empty trigger hotkey");
        return;
    }

    m_triggerHotkey = std::make_unique<QHotkey>(keys, true, this);

    connect(m_triggerHotkey.get(), &QHotkey::activated, this,
            [this]() { emit triggerActivated(); });

    if (!m_triggerHotkey->isRegistered()) {
        SPDLOG_WARN("Failed to register trigger hotkey {}", keys.toString());
    }
    else {
        SPDLOG_INFO("Trigger hotkey registered: {}", keys.toString());
    }
}

void VoiceHotkey::registerModeSwitchShortcut()
{
    const QString rawKeys =
        QString::fromStdString(appConfig().settings.modeSwitchHotkey).trimmed();

    if (rawKeys.isEmpty()) {
        SPDLOG_DEBUG("Skipping empty mode-switch hotkey");
        return;
    }

    const QString singleKey = canonicalSingleKeyName(rawKeys);
    if (!singleKey.isEmpty()) {
        auto hotkey = std::make_unique<SingleKeyHotkey>(this);
        connect(hotkey.get(), &SingleKeyHotkey::activated, this,
                [this]() { emit modeSwitchActivated(); });

        if (hotkey->registerKey(singleKey)) {
            m_modeSwitchSingleKeyHotkey = std::move(hotkey);
            SPDLOG_INFO("Mode-switch hotkey registered: {}",
                        singleKey.toStdString());
        }
        else {
            SPDLOG_WARN("Failed to register mode-switch hotkey {}",
                        rawKeys.toStdString());
        }
        return;
    }

    const QKeySequence keys(rawKeys);

    if (keys.isEmpty()) {
        SPDLOG_DEBUG("Skipping empty mode-switch hotkey");
        return;
    }

    m_modeSwitchHotkey = std::make_unique<QHotkey>(keys, true, this);

    connect(m_modeSwitchHotkey.get(), &QHotkey::activated, this,
            [this]() { emit modeSwitchActivated(); });

    if (!m_modeSwitchHotkey->isRegistered()) {
        SPDLOG_WARN("Failed to register mode-switch hotkey {}",
                    keys.toString());
    }
    else {
        SPDLOG_INFO("Mode-switch hotkey registered: {}", keys.toString());
    }
}

void VoiceHotkey::registerRevisionShortcut()
{
    const QString rawKeys =
        QString::fromStdString(appConfig().settings.revisionHotkey).trimmed();
    if (rawKeys.isEmpty()) {
        return;
    }

    const QString singleKey = canonicalSingleKeyName(rawKeys);
    if (!singleKey.isEmpty()) {
        auto hotkey = std::make_unique<SingleKeyHotkey>(this);
        connect(hotkey.get(), &SingleKeyHotkey::activated, this,
                &VoiceHotkey::revisionActivated);
        if (hotkey->registerKey(singleKey)) {
            m_revisionSingleKeyHotkey = std::move(hotkey);
        }
        else {
            SPDLOG_WARN("Failed to register revision hotkey {}",
                        rawKeys.toStdString());
        }
        return;
    }

    const QKeySequence keys(rawKeys);
    if (keys.isEmpty()) {
        return;
    }
    m_revisionHotkey = std::make_unique<QHotkey>(keys, true, this);
    connect(m_revisionHotkey.get(), &QHotkey::activated, this,
            &VoiceHotkey::revisionActivated);
    if (!m_revisionHotkey->isRegistered()) {
        SPDLOG_WARN("Failed to register revision hotkey {}", keys.toString());
    }
}

void VoiceHotkey::reregisterRevisionShortcut()
{
    if (m_revisionHotkey) {
        m_revisionHotkey->setRegistered(false);
        m_revisionHotkey.reset();
    }
    if (m_revisionSingleKeyHotkey) {
        m_revisionSingleKeyHotkey->unregister();
        m_revisionSingleKeyHotkey.reset();
    }
    registerRevisionShortcut();
}

void VoiceHotkey::reregisterTriggerShortcut()
{
    if (m_triggerHotkey) {
        m_triggerHotkey->setRegistered(false);
        m_triggerHotkey.reset();
    }
    if (m_triggerSingleKeyHotkey) {
        m_triggerSingleKeyHotkey->unregister();
        m_triggerSingleKeyHotkey.reset();
    }
    registerTriggerShortcut();
}

void VoiceHotkey::reregisterModeSwitchShortcut()
{
    if (m_modeSwitchHotkey) {
        m_modeSwitchHotkey->setRegistered(false);
        m_modeSwitchHotkey.reset();
    }
    if (m_modeSwitchSingleKeyHotkey) {
        m_modeSwitchSingleKeyHotkey->unregister();
        m_modeSwitchSingleKeyHotkey.reset();
    }
    registerModeSwitchShortcut();
}

void VoiceHotkey::unregisterShortcuts()
{
    if (m_revisionHotkey) {
        m_revisionHotkey->setRegistered(false);
        m_revisionHotkey.reset();
    }
    if (m_revisionSingleKeyHotkey) {
        m_revisionSingleKeyHotkey->unregister();
        m_revisionSingleKeyHotkey.reset();
    }
    if (m_triggerHotkey) {
        m_triggerHotkey->setRegistered(false);
        m_triggerHotkey.reset();
    }
    if (m_modeSwitchHotkey) {
        m_modeSwitchHotkey->setRegistered(false);
        m_modeSwitchHotkey.reset();
    }
    if (m_triggerSingleKeyHotkey) {
        m_triggerSingleKeyHotkey->unregister();
        m_triggerSingleKeyHotkey.reset();
    }
    if (m_modeSwitchSingleKeyHotkey) {
        m_modeSwitchSingleKeyHotkey->unregister();
        m_modeSwitchSingleKeyHotkey.reset();
    }
}

} // namespace zenny
