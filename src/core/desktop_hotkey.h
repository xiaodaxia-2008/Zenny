#pragma once
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace zenny::core
{
std::string canonicalSingleKeyName(std::string_view name);

class DesktopHotkey
{
public:
    virtual ~DesktopHotkey() = default;
    virtual std::expected<void, std::string>
    start(const std::string &shortcut, std::function<void()> callback,
          std::string id = {}, std::string description = {}) = 0;
    virtual std::expected<void, std::string> commit()
    {
        return {};
    }
    virtual void stop() = 0;

    // True when the desktop keeps its own copy of global shortcut bindings
    // that the user can also edit outside the app (GNOME's global shortcut
    // store). Hotkeys saved in the app are then pushed to that store so the
    // system settings show the same keys.
    virtual bool syncsDesktopBindings() const
    {
        return false;
    }
    // Replaces the desktop binding of an existing shortcut id; an empty
    // shortcut removes it. Returns false when the desktop does not know the id
    // or cannot represent the shortcut.
    virtual bool setDesktopBinding(std::string_view /*id*/,
                                   const std::string & /*shortcut*/)
    {
        return false;
    }
};

std::unique_ptr<DesktopHotkey> createDesktopHotkey();
} // namespace zenny::core
