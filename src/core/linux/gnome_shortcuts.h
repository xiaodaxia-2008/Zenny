#pragma once
#include <gio/gio.h>

#include <string>

namespace zenny::core
{
// Writes Zenny's global shortcut bindings into GNOME's shortcut store: the
// same settings that GNOME Settings shows and that the xdg-desktop-portal
// GNOME backend reads when the app binds shortcuts. A saved hotkey is pushed
// once from the app side; nothing is read back or polled.
class GnomeShortcutStore
{
public:
    static bool available();
    explicit GnomeShortcutStore(std::string appId);
    ~GnomeShortcutStore();
    GnomeShortcutStore(const GnomeShortcutStore &) = delete;
    GnomeShortcutStore &operator=(const GnomeShortcutStore &) = delete;

    // Replaces the binding of an already known shortcut id; an empty shortcut
    // removes the id from the store. Unknown ids are left alone so first-time
    // binding keeps going through the portal dialog.
    // The running portal session picks the change up when the app re-binds
    // its shortcuts from this store.
    bool update(const std::string &shortcutId, const std::string &shortcut);

private:
    std::string m_appId;
    GSettings *m_settings = nullptr;
};
} // namespace zenny::core
