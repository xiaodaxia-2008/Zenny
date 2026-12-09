#pragma once

#include <QObject>
#include <memory>

class QHotkey;

namespace zenny
{

class SingleKeyHotkey;

class VoiceHotkey final : public QObject
{
    Q_OBJECT

public:
    explicit VoiceHotkey(QObject *parent = nullptr);
    ~VoiceHotkey() override;

    void reregisterTriggerShortcut();
    void reregisterModeSwitchShortcut();
    void reregisterRevisionShortcut();

signals:
    void triggerActivated();
    void modeSwitchActivated();
    void revisionActivated();

private:
    void registerShortcuts();
    void unregisterShortcuts();
    void registerTriggerShortcut();
    void registerModeSwitchShortcut();
    void registerRevisionShortcut();

    std::unique_ptr<QHotkey> m_triggerHotkey;
    std::unique_ptr<QHotkey> m_modeSwitchHotkey;
    std::unique_ptr<QHotkey> m_revisionHotkey;
    std::unique_ptr<SingleKeyHotkey> m_triggerSingleKeyHotkey;
    std::unique_ptr<SingleKeyHotkey> m_modeSwitchSingleKeyHotkey;
    std::unique_ptr<SingleKeyHotkey> m_revisionSingleKeyHotkey;
};

} // namespace zenny
